package com.miaoweiwei.flowcast;

import java.text.SimpleDateFormat;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Date;
import java.util.Deque;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;

/** UI-thread session measurements and locally generated, redacted event descriptions. */
final class TvDiagnostics {
    private static final long MIN_WINDOW_NS = 500_000_000L;
    private static final long MAX_WINDOW_NS = 5_000_000_000L;
    private final Deque<String> events = new ArrayDeque<>();
    private final SimpleDateFormat clock = new SimpleDateFormat("HH:mm:ss", Locale.ROOT);
    private boolean baseline;
    private long previousTimeNs, previousSession, previousFullscreen;
    private int previousDecoderGeneration;
    private int previousFrames, previousDecoded, previousPresented;
    private int lastSeenFrames, lastSeenDecoded, lastSeenPresented;
    private Rates measured = Rates.UNAVAILABLE;
    private Rates fullscreen;
    private long fullscreenTimeNs;
    private boolean foregroundActive, fullscreenVideo;
    private long fullscreenSequence;
    private volatile long fullscreenPeriod; // UI writes, bridge thread reads alongside the frame counters.

    void setForegroundActive(boolean active) {
        foregroundActive = active;
        updateFullscreenPeriod();
    }

    void setFullscreenVideo(boolean shown) {
        fullscreenVideo = shown;
        updateFullscreenPeriod();
    }

    private void updateFullscreenPeriod() {
        if (!foregroundActive || !fullscreenVideo) fullscreenPeriod = 0;
        else if (fullscreenPeriod == 0) fullscreenPeriod = ++fullscreenSequence;
    }

    long fullscreenPeriod() { return fullscreenPeriod; }

    private static final class Rates {
        static final Rates UNAVAILABLE = new Rates(-1, -1, -1, 0);
        final double receive, decode, presented;
        final long windowMs;

        Rates(double receive, double decode, double presented, long windowMs) {
            this.receive = receive;
            this.decode = decode;
            this.presented = presented;
            this.windowMs = windowMs;
        }

        void addTo(Map<String, Object> data) {
            data.put("receiveFps", receive);
            data.put("decodeFps", decode);
            data.put("presentedFps", presented);
            data.put("sampleWindowMs", windowMs);
        }
    }

    void event(String description) {
        if (events.size() == 80) events.removeFirst();
        events.addLast(clock.format(new Date()) + "  " + description);
    }

    void resetRates() {
        baseline = false;
        measured = Rates.UNAVAILABLE;
        fullscreen = null;
    }

    void sample(int clients, long session, int decoderGeneration, int frames, int decoded, int presented,
                long fullscreenPeriod, long now) {
        if (clients <= 0) {
            resetRates();
            return;
        }
        long elapsed = now - previousTimeNs;
        // Short polls do not advance the rate window, but can reveal a counter reset within it.
        boolean countersDropped = frames < lastSeenFrames || decoded < lastSeenDecoded || presented < lastSeenPresented;
        lastSeenFrames = frames;
        lastSeenDecoded = decoded;
        lastSeenPresented = presented;
        if (!baseline || session != previousSession || decoderGeneration != previousDecoderGeneration ||
                elapsed <= 0 || elapsed > MAX_WINDOW_NS || countersDropped) {
            resetRates();
        } else if (elapsed < MIN_WINDOW_NS) {
            // An extra settings/pairing poll must not turn a few microseconds into an FPS spike.
            return;
        } else {
            double seconds = elapsed / 1.0e9;
            measured = new Rates((frames - previousFrames) / seconds, (decoded - previousDecoded) / seconds,
                (presented - previousPresented) / seconds, elapsed / 1_000_000L);
            if (fullscreenPeriod != 0 && fullscreenPeriod == previousFullscreen) {
                fullscreen = measured;
                fullscreenTimeNs = now;
            }
        }
        baseline = true;
        previousTimeNs = now;
        previousSession = session;
        previousDecoderGeneration = decoderGeneration;
        previousFrames = frames;
        previousDecoded = decoded;
        previousPresented = presented;
        previousFullscreen = fullscreenPeriod;
    }

    private Rates current(long now) {
        long age = now - previousTimeNs;
        return baseline && age >= 0 && age <= MAX_WINDOW_NS ? measured : Rates.UNAVAILABLE;
    }

    String describeRates(long now) {
        Rates rates = current(now);
        if (rates == Rates.UNAVAILABLE) return "帧率尚未采样";
        return String.format(Locale.ROOT, "接收 %.1f fps   解码 %.1f fps   呈现 %.1f fps",
            rates.receive, rates.decode, rates.presented);
    }

    String recent(int limit) {
        StringBuilder list = new StringBuilder();
        Iterator<String> iterator = events.descendingIterator();
        for (int i = 0; i < limit && iterator.hasNext(); i++) {
            if (i != 0) list.append('\n');
            list.append(iterator.next());
        }
        return list.toString();
    }

    Map<String, Object> report(Map<String, Object> stats, long nowNs) {
        Map<String, Object> data = new LinkedHashMap<>();
        data.put("schemaVersion", 2);
        data.put("timestampMs", System.currentTimeMillis());
        data.put("stats", stats);
        current(nowNs).addTo(data);
        if (fullscreen != null && current(nowNs) != Rates.UNAVAILABLE) {
            Map<String, Object> last = new LinkedHashMap<>();
            fullscreen.addTo(last);
            last.put("ageMs", (nowNs - fullscreenTimeNs) / 1_000_000L);
            data.put("lastFullscreenSample", last);
        }
        data.put("events", new ArrayList<>(events));
        return data;
    }
}
