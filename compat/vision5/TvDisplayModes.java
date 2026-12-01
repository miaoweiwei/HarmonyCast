package com.miaoweiwei.flowcast;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/** Receiver input sizes. The system display and the AVC decoder have independent limits. */
final class TvDisplayModes {
    interface DecoderProbe {
        boolean supports(int width, int height, int fps);
    }

    static final class Mode {
        final String id;
        final String label;
        final int width;
        final int height;
        final int fps;

        Mode(String id, String label, int width, int height) {
            this(id, label, width, height, 30);
        }

        Mode(String id, String label, int width, int height, int fps) {
            this.id = id;
            this.label = label;
            this.width = width;
            this.height = height;
            this.fps = fps;
        }

        long area() {
            return (long) width * height;
        }

        boolean within1080p() {
            return area() <= 1920L * 1080;
        }

        Mode withFps(int rate) {
            return new Mode(id, label, width, height, rate);
        }

        boolean smootherThan(Mode other) {
            if (within1080p() != other.within1080p()) return within1080p();
            if (!within1080p()) return area() < other.area();
            if (fps != other.fps) return fps > other.fps;
            return area() > other.area();
        }
    }

    final List<Mode> choices;
    private final int sharedFps;

    private TvDisplayModes(List<Mode> sizes, int sharedFps) {
        this.sharedFps = sharedFps;
        Mode largest = sizes.get(0);
        Mode smooth = sizes.get(0);
        for (int index = 0; index < sizes.size(); index++) {
            Mode tested = sizes.get(index);
            if (tested.smootherThan(smooth)) smooth = tested;
            // Regular modes share one service profile across live size changes.
            Mode regular = tested.withFps(tested.within1080p() ? sharedFps : 30);
            sizes.set(index, regular);
            if (index == 0 || regular.area() > largest.area()) largest = regular;
        }
        sizes.add(0, new Mode("auto", "自动", largest.width, largest.height, largest.fps));
        sizes.add(1, new Mode("smooth", "流畅优先", smooth.width, smooth.height, smooth.fps));
        choices = Collections.unmodifiableList(sizes);
    }

    static TvDisplayModes detect(int screenWidth, int screenHeight, float refreshRate, DecoderProbe decoder) {
        Mode[] candidates = {
            new Mode("screen", "本机屏幕", screenWidth, screenHeight),
            new Mode("720p", "720p", 1280, 720),
            new Mode("1080p", "1080p", 1920, 1080),
            new Mode("1440p", "1440p", 2560, 1440),
            new Mode("4k", "4K", 3840, 2160)
        };
        List<Mode> sizes = new ArrayList<>();
        boolean shared60 = refreshRate >= 59f;
        for (Mode mode : candidates) {
            if (mode.width <= 0 || mode.height <= 0 || mode.width > 4096 || mode.height > 4096) continue;
            if (!decoder.supports(mode.width, mode.height, 30)) continue;
            if (mode.within1080p()) {
                if (refreshRate >= 59f && decoder.supports(mode.width, mode.height, 60)) mode = mode.withFps(60);
                else shared60 = false;
            }
            sizes.add(mode);
        }
        // Vision 5 retains its existing 720p30 fallback if codec enumeration is unavailable.
        if (sizes.isEmpty()) {
            sizes.add(candidates[1]);
            shared60 = false;
        }
        return new TvDisplayModes(sizes, shared60 ? 60 : 30);
    }

    int serviceFps(Mode mode) {
        return mode.id.equals("smooth") ? mode.fps : sharedFps;
    }

    Mode resolve(String savedId) {
        for (Mode mode : choices) if (mode.id.equals(savedId)) return mode;
        return choices.get(0);
    }
}
