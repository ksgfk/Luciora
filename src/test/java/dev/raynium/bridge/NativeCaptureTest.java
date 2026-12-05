package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.raynium.client.renderpearl.CommandTape;
import java.nio.file.Path;
import java.util.ArrayList;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
@Tag("native")
class NativeCaptureTest {
    private final TextureReadbacks readbacks = new TextureReadbacks();
    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void oddWidthReadbackSurvivesRecordingTextureClosure(NativeEnvironment.Backend backend) throws Exception {
        try (var environment = new NativeEnvironment(NativeTestSupport.locate(gameDirectory), backend, NativeTestSupport.validation(),
                                                     NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = environment.createRuntime();
             var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var texture = renderer.createTexture(127, 65, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var tape = new CommandTape(renderer)) {
            var region = new CommandTape.Region(texture, 0, 0, 0, 0, 127, 65);
            tape.clearColor(region, 1, 0, 0, 1);
            readbacks.copy(renderer, tape, region, 8100);
            texture.close();
            assertTrue(renderer.awaitSubmission(tape.submit().sequence(), -1));
            byte[] pixels = readbacks.take(renderer, 8100).orElseThrow().rgba();
            assertEquals(127 * 65 * 4, pixels.length);
            for (int i = 0; i < pixels.length; i += 4) {
                assertEquals(255, Byte.toUnsignedInt(pixels[i]));
                assertEquals(255, Byte.toUnsignedInt(pixels[i + 3]));
            }
        }
    }

    @TempDir
    Path gameDirectory;
}
