package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.device.GpuSurface.PresentMode;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.api.parallel.Execution;
import org.junit.jupiter.api.parallel.ExecutionMode;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.junit.jupiter.params.provider.ValueSource;
import org.slf4j.Logger;
@Tag("native")
@Execution(ExecutionMode.SAME_THREAD)
class NativeRuntimeTest {
    @TempDir
    Path gameDirectory;
    private NativeLibraryLocator.Payload payload;
    private final List<String> events = new ArrayList<>();
    private final Logger logger = NativeTestSupport.recordingLogger(events);

    @BeforeEach
    void locatePayload() throws Exception {
        payload = NativeTestSupport.locate(gameDirectory);
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void loadsVerifiedPayloadBeyondWindowsMaxPath(NativeEnvironment.Backend backend) throws Exception {
        Path nested = gameDirectory;
        for (int i = 0; i < 5; i++)
            nested = nested.resolve("long game directory 测试 ".repeat(3) + i);
        var longPayload = NativeTestSupport.locate(nested);
        assertTrue(longPayload.libraryPath().toString().length() > 350);
        try (var environment = new NativeEnvironment(longPayload, backend, NativeTestSupport.validation(), logger);
             var runtime = environment.createRuntime()) {
            assertTrue(runtime.deviceInfo().maxTextureSize() > 0);
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void environmentWithoutRuntimeClosesAndCanBeRecreated(NativeEnvironment.Backend backend) {
        for (int iteration = 0; iteration < 2; iteration++) {
            try (var environment = new NativeEnvironment(payload, backend, NativeTestSupport.validation(), logger)) {
                events.clear();
                environment.close();
                environment.close();
                assertThrows(IllegalStateException.class, () -> environment.createRuntime());
            }
            assertEquals(List.of("Luciora native environment destroyed", "Luciora native library closed"), events);
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void destroyRuntimeWithLiveRendererReturnsFailureAndKeepsRuntimeUsable(NativeEnvironment.Backend backend) throws Exception {
        try (var environment = new NativeEnvironment(payload, backend, NativeTestSupport.validation(), logger); var runtime = environment.createRuntime();
             var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode())) {
            var runtimeHandle = MethodHandles.privateLookupIn(NativeRuntime.class, MethodHandles.lookup())
                                    .findVarHandle(NativeRuntime.class, "handle", MemorySegment.class);
            assertThrows(IllegalStateException.class, () -> renderer.bindings.destroyRuntime((MemorySegment)runtimeHandle.get(runtime)));
            assertTrue(runtime.deviceInfo().maxTextureSize() > 0);
            renderer.flush();
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void runtimeRecreationKeepsEnvironmentAlive(NativeEnvironment.Backend backend) {
        try (var environment = new NativeEnvironment(payload, backend, NativeTestSupport.validation(), logger)) {
            for (int iteration = 0; iteration < 2; iteration++) {
                try (var runtime = environment.createRuntime()) {
                    assertThrows(IllegalStateException.class, environment::close);
                    assertThrows(IllegalStateException.class, () -> environment.createRuntime());
                    events.clear();
                    runtime.close();
                    runtime.close();
                }
                assertEquals(List.of("Luciora runtime destroyed"), events);
            }
        }
        assertEquals(List.of("Luciora runtime destroyed", "Luciora native environment destroyed",
                             "Luciora native library closed"),
                     events);
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void rejectsLifecycleCallsFromAnotherThread(NativeEnvironment.Backend backend) throws InterruptedException {
        try (var environment = new NativeEnvironment(payload, backend, NativeTestSupport.validation(), logger);
             var library = new NativeLibrary(payload, logger);
             var runtime = environment.createRuntime()) {
            for (Runnable operation : List.<Runnable>of(runtime::close, environment::close,
                                                        () -> environment.createRuntime(), library.bindings()::destroyEnvironment, () -> library.bindings().createRuntime(null))) {
                var rejection = new AtomicReference<Throwable>();
                var thread = new Thread(() -> {
                    try {
                        operation.run();
                    } catch (Throwable failure) {
                        rejection.set(failure);
                    }
                });
                thread.start();
                thread.join();
                assertInstanceOf(IllegalStateException.class, rejection.get());
            }
            assertFalse(events.contains("Luciora runtime destroyed"));
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void duplicateEnvironmentCannotDestroyOriginalOwner(NativeEnvironment.Backend backend) {
        try (var environment = new NativeEnvironment(payload, backend, NativeTestSupport.validation(), logger)) {
            for (var requested : NativeTestSupport.supportedBackends()) {
                var failure = assertThrows(IllegalStateException.class,
                                           () -> new NativeEnvironment(payload, requested, NativeTestSupport.validation(), logger));
                assertTrue(failure.getMessage().contains("lc_init_env"));
            }
            try (var runtime = environment.createRuntime();
                 var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode())) {
                assertTrue(runtime.deviceInfo().maxTextureSize() > 0);
            }
        }
    }

    @ParameterizedTest
    @ValueSource(booleans = {false, true})
    void earlyD3D12EnvironmentSupportsRuntimeRecreation(boolean validation) {
        if (!NativePlatform.current().supportsBackend(NativeEnvironment.Backend.D3D12)) {
            assertThrows(IllegalStateException.class, () -> new NativeEnvironment(payload, NativeEnvironment.Backend.D3D12, validation, logger));
            return;
        }
        try (var environment = new NativeEnvironment(payload, NativeEnvironment.Backend.D3D12, validation, logger);
             var window = new NativeWindowSurfaceTest.Window()) {
            for (int i = 0; i < 2; i++)
                try (var runtime = environment.createRuntime();
                     var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                     var chain = window.attach(renderer, 640, 360, PresentMode.IMMEDIATE)) {
                    assertTrue(NativeTestSupport.blit(renderer, chain));
                }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void nativeGuardsPreserveEnvironmentAndRuntime(NativeEnvironment.Backend backend) throws Throwable {
        try (var abi = new NativeTestSupport(gameDirectory)) {
            abi.envDesc.set(ValueLayout.JAVA_INT, 4, backend.nativeValue());
            assertEquals(0, abi.initEnv(abi.envDesc));
            assertEquals(1, abi.initEnv(abi.envDesc));

            abi.desc.set(ValueLayout.JAVA_INT, 4, 2);
            assertEquals(1, abi.create(abi.desc, abi.output));
            abi.desc.set(ValueLayout.JAVA_INT, 4, 0);
            assertEquals(0, abi.create(abi.desc, abi.output));
            MemorySegment first = abi.output.get(ValueLayout.ADDRESS, 0);
            assertEquals(1, abi.destroyEnv());

            assertEquals(1, abi.create(abi.desc, abi.output));
            assertEquals(MemorySegment.NULL, abi.output.get(ValueLayout.ADDRESS, 0));
            abi.destroy(first);
            assertEquals(0, abi.create(abi.desc, abi.output));
            abi.destroy(abi.output.get(ValueLayout.ADDRESS, 0));
            assertEquals(0, abi.destroyEnv());
        }
    }
}
