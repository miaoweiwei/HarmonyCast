package com.miaoweiwei.flowcast;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Collections;
import java.util.Map;

public final class TvDiagnosticsTest {
    private static final long SECOND = 1_000_000_000L;
    private static final long SESSION = 0xfedcba98L;

    private static Map<String, Object> report(TvDiagnostics diagnostic, long now) {
        return diagnostic.report(Collections.emptyMap(), now);
    }

    private static void rates(Map<String, Object> report, double receive, double decode, double presented) {
        assert report.get("receiveFps").equals(receive) : report;
        assert report.get("decodeFps").equals(decode) : report;
        assert report.get("presentedFps").equals(presented) : report;
    }

    private static void sessionMeasurements() {
        TvDiagnostics d = new TvDiagnostics();
        rates(report(d, 0), -1, -1, -1);
        d.sample(0, 0, 1, 99, 99, 99, 0, 0);
        d.sample(0, 0, 1, 99, 99, 99, 0, SECOND);
        rates(report(d, SECOND), -1, -1, -1);
        d.sample(1, SESSION, 1, 10, 8, 5, 1, 2 * SECOND);
        rates(report(d, 2 * SECOND), -1, -1, -1);
        d.sample(1, SESSION, 1, 70, 63, 50, 1, 3 * SECOND);
        rates(report(d, 3 * SECOND), 60, 55, 45);
        assert report(d, 3 * SECOND).get("sampleWindowMs").equals(1000L);
        d.sample(1, SESSION, 1, 70, 63, 50, 1, 3 * SECOND + 100);
        rates(report(d, 3 * SECOND + 100), 60, 55, 45); // An extra settings poll is too close.
        d.sample(1, SESSION, 1, 70, 63, 50, 1, 4 * SECOND);
        rates(report(d, 4 * SECOND), 0, 0, 0); // A stationary connected sender can measure zero.
        d.sample(1, SESSION + 1, 1, 170, 163, 150, 1, 5 * SECOND);
        rates(report(d, 5 * SECOND), -1, -1, -1); // Owner replaced with larger counters.
        d.sample(1, SESSION + 1, 1, 180, 1, 160, 1, 6 * SECOND);
        rates(report(d, 6 * SECOND), -1, -1, -1); // Decoder counter reset.
        d.sample(1, SESSION + 1, 1, 210, 21, 175, 1, 7 * SECOND);
        rates(report(d, 7 * SECOND), 30, 20, 15);
        rates(report(d, 15 * SECOND), -1, -1, -1); // No reply to a poll.
        d.sample(1, SESSION + 1, 1, 500, 200, 400, 1, 15 * SECOND);
        rates(report(d, 15 * SECOND), -1, -1, -1);
        d.sample(1, SESSION + 1, 1, 530, 230, 410, 1, 16 * SECOND);
        rates(report(d, 16 * SECOND), 30, 30, 10);
        d.sample(0, SESSION + 1, 1, 530, 230, 410, 0, 17 * SECOND);
        rates(report(d, 17 * SECOND), -1, -1, -1);
        // Older bridges and senders without an event channel may use generation zero.
        d.sample(1, 0, 1, 540, 240, 420, 0, 18 * SECOND);
        d.sample(1, 0, 1, 555, 253, 430, 0, 19 * SECOND);
        rates(report(d, 19 * SECOND), 15, 13, 10);
        d.resetRates(); // Explicit bridge teardown or disconnect before another stats reply.
        rates(report(d, 19 * SECOND), -1, -1, -1);
    }

    private static void videoModeResetBetweenPolls() {
        TvDiagnostics d = new TvDiagnostics();
        d.sample(1, SESSION, 1, 0, 0, 0, 1, 0);
        d.sample(1, SESSION, 1, 4, 4, 4, 1, SECOND);
        d.sample(1, SESSION, 1, 16, 16, 16, 1, SECOND + SECOND / 4);
        rates(report(d, SECOND + SECOND / 4), 4, 4, 4);

        // A video mode change resets the native receive counter while the same sender is connected.
        // The new mode has already received more frames than the last complete window recorded.
        long reset = SECOND + 2 * SECOND / 5;
        d.sample(1, SESSION, 1, 6, 22, 22, 1, reset);
        Map<String, Object> afterReset = report(d, reset);
        rates(afterReset, -1, -1, -1);
        assert !afterReset.containsKey("lastFullscreenSample");
        d.sample(1, SESSION, 1, 36, 52, 52, 1, reset + SECOND / 2);
        rates(report(d, reset + SECOND / 2), 60, 60, 60);
    }

    private static void decoderReplacedBetweenPolls() {
        TvDiagnostics d = new TvDiagnostics();
        d.sample(1, SESSION, 1, 0, 0, 0, 1, 0);
        d.sample(1, SESSION, 1, 12, 10, 8, 1, SECOND);
        assert report(d, SECOND).containsKey("lastFullscreenSample");

        // The new mode has caught up with the old receive count before the next stats reply.
        // Its first samples arrive with the settings panel open.
        d.sample(1, SESSION, 2, 12, 22, 20, 0, 2 * SECOND);
        Map<String, Object> replaced = report(d, 2 * SECOND);
        rates(replaced, -1, -1, -1);
        assert !replaced.containsKey("lastFullscreenSample");
        d.sample(1, SESSION, 2, 42, 52, 50, 0, 3 * SECOND);
        Map<String, Object> recovered = report(d, 3 * SECOND);
        rates(recovered, 30, 30, 30);
        assert !recovered.containsKey("lastFullscreenSample");
    }

    @SuppressWarnings("unchecked")
    private static void fullscreenReport() {
        TvDiagnostics d = new TvDiagnostics();
        d.sample(1, 10, 1, 0, 0, 0, 0, 0);
        d.sample(1, 10, 1, 60, 55, 50, 1, SECOND);
        assert !report(d, SECOND).containsKey("lastFullscreenSample"); // Menu closed mid-interval.
        d.sample(1, 10, 1, 120, 105, 95, 1, 2 * SECOND);
        d.sample(1, 10, 1, 170, 150, 100, 0, 3 * SECOND);
        Map<String, Object> open = report(d, 3 * SECOND);
        rates(open, 50, 45, 5);
        Map<String, Object> fullscreen = (Map<String, Object>) open.get("lastFullscreenSample");
        rates(fullscreen, 60, 50, 45);
        assert fullscreen.get("sampleWindowMs").equals(1000L);
        assert fullscreen.get("ageMs").equals(1000L);
        d.sample(1, 11, 1, 200, 170, 130, 2, 4 * SECOND);
        assert !report(d, 4 * SECOND).containsKey("lastFullscreenSample");
    }

    @SuppressWarnings("unchecked")
    private static void fullscreenAcrossHome() {
        TvDiagnostics d = new TvDiagnostics();
        d.setForegroundActive(true);
        assert d.fullscreenPeriod() == 0; // Foreground controls or standby without fullscreen video.
        d.setFullscreenVideo(true);
        d.sample(1, SESSION, 1, 0, 0, 0, d.fullscreenPeriod(), 0);
        d.sample(1, SESSION, 1, 60, 55, 45, d.fullscreenPeriod(), SECOND);
        rates((Map<String, Object>) report(d, SECOND).get("lastFullscreenSample"), 60, 55, 45);

        d.setForegroundActive(false);
        d.setForegroundActive(true); // Home and return between two polls, controls remained hidden.
        d.sample(1, SESSION, 1, 62, 56, 46, d.fullscreenPeriod(), 2 * SECOND);
        Map<String, Object> afterQuickReturn = (Map<String, Object>) report(d, 2 * SECOND).get("lastFullscreenSample");
        rates(afterQuickReturn, 60, 55, 45);
        assert afterQuickReturn.get("ageMs").equals(1000L);
        d.setForegroundActive(false);
        d.setFullscreenVideo(true); // A late UI callback while in the background must not resume sampling.
        d.sample(1, SESSION, 1, 63, 57, 47, d.fullscreenPeriod(), 3 * SECOND);
        d.sample(1, SESSION, 1, 64, 58, 48, d.fullscreenPeriod(), 4 * SECOND);
        Map<String, Object> hidden = (Map<String, Object>) report(d, 4 * SECOND).get("lastFullscreenSample");
        rates(hidden, 60, 55, 45);
        assert hidden.get("ageMs").equals(3000L);

        d.setForegroundActive(true);
        d.sample(1, SESSION, 1, 70, 65, 54, d.fullscreenPeriod(), 5 * SECOND);
        rates((Map<String, Object>) report(d, 5 * SECOND).get("lastFullscreenSample"), 60, 55, 45);
        d.sample(1, SESSION, 1, 100, 94, 82, d.fullscreenPeriod(), 6 * SECOND);
        rates((Map<String, Object>) report(d, 6 * SECOND).get("lastFullscreenSample"), 30, 29, 28);
    }

    private static void fallbackFiles(File root) throws IOException {
        File documents = new File(root, "Documents");
        File internal = new File(root, "files");
        byte[] json = "{\"presentedFps\":45,\"note\":\"电视\"}".getBytes(StandardCharsets.UTF_8);
        String first = TvDiagnosticFiles.save(() -> documents, () -> internal, json);
        File external = new File(first);
        assert external.getParentFile().equals(documents);
        assert external.getName().startsWith("FlowCast-diagnostics-") && first.endsWith(".json");
        assert Arrays.equals(Files.readAllBytes(external.toPath()), json);
        assert !internal.exists();
        // A mounted, non-null external path can still fail to create a report.
        String second = TvDiagnosticFiles.save(() -> external, () -> internal, json);
        File recovered = new File(second);
        assert recovered.getParentFile().equals(internal);
        assert Arrays.equals(Files.readAllBytes(recovered.toPath()), json);
        String third = TvDiagnosticFiles.save(() -> { throw new SecurityException(); }, () -> internal, json);
        assert !third.equals(second) && Arrays.equals(Files.readAllBytes(new File(third).toPath()), json);
        try {
            TvDiagnosticFiles.save(() -> external, () -> null, json);
            throw new AssertionError("Reported success without a writable app directory");
        } catch (IOException expected) {
            assert Arrays.equals(Files.readAllBytes(external.toPath()), json);
        }
    }

    public static void main(String[] args) throws IOException {
        if (!TvDiagnosticsTest.class.desiredAssertionStatus()) throw new IllegalStateException("Run with -ea");
        sessionMeasurements();
        videoModeResetBetweenPolls();
        decoderReplacedBetweenPolls();
        fullscreenReport();
        fullscreenAcrossHome();
        fallbackFiles(Files.createTempDirectory(new File(args[0]).toPath(), "tv-report-").toFile());
        System.out.println("PASS TV frame rates, session changes, sample gaps, fullscreen and storage fallbacks");
    }
}
