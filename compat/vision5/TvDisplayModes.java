package com.miaoweiwei.flowcast;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

import ohos.media.codec.CodecDescription;
import ohos.media.codec.CodecDescriptionList;
import ohos.media.common.Format;

/** Receiver input sizes. The system display and the AVC decoder have independent limits. */
final class TvDisplayModes {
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
    }

    final List<Mode> choices;

    final int maxFps;

    private TvDisplayModes(List<Mode> sizes, int maxFps) {
        this.maxFps = maxFps;
        Mode largest = sizes.get(0);
        for (Mode mode : sizes) {
            if ((long) mode.width * mode.height > (long) largest.width * largest.height) largest = mode;
        }
        sizes.add(0, new Mode("auto", "自动", largest.width, largest.height, largest.fps));
        choices = Collections.unmodifiableList(sizes);
    }

    static TvDisplayModes detect(int screenWidth, int screenHeight, float refreshRate) {
        Mode[] candidates = {
            new Mode("screen", "本机屏幕", screenWidth, screenHeight),
            new Mode("720p", "720p", 1280, 720),
            new Mode("1080p", "1080p", 1920, 1080),
            new Mode("1440p", "1440p", 2560, 1440),
            new Mode("4k", "4K", 3840, 2160)
        };
        List<Mode> sizes = new ArrayList<>();
        boolean supports60 = refreshRate >= 59f;
        try {
            CodecDescriptionList codecs = new CodecDescriptionList();
            for (Mode mode : candidates) {
                if (mode.width <= 0 || mode.height <= 0 || mode.width > 4096 || mode.height > 4096) continue;
                Format format = new Format();
                format.putStringValue(Format.MIME, Format.VIDEO_AVC);
                format.putIntValue(Format.WIDTH, mode.width);
                format.putIntValue(Format.HEIGHT, mode.height);
                if (!supports(codecs, format, 30)) continue;
                sizes.add(mode);
                if (supports60 && lowResolution(mode)) supports60 = supports(codecs, format, 60);
            }
        } catch (RuntimeException | LinkageError ignored) {
            supports60 = false;
        }
        // Preserve 30 fps targets even when capability enumeration is unavailable.
        if (sizes.isEmpty()) {
            sizes.add(candidates[1]);
            supports60 = false;
        }
        if (supports60) {
            for (int index = 0; index < sizes.size(); index++) {
                Mode mode = sizes.get(index);
                if (lowResolution(mode)) {
                    sizes.set(index, new Mode(mode.id, mode.label, mode.width, mode.height, 60));
                }
            }
        }
        return new TvDisplayModes(sizes, supports60 ? 60 : 30);
    }

    private static boolean lowResolution(Mode mode) {
        return (long) mode.width * mode.height <= 1920L * 1080;
    }

    private static boolean supports(CodecDescriptionList codecs, Format format, int fps) {
        format.putIntValue(Format.FRAME_RATE, fps);
        for (CodecDescription codec : codecs.findDecoder(format)) {
            if (!codec.isSoftware() && !codec.getName().endsWith(".secure")) return true;
        }
        return false;
    }

    Mode resolve(String savedId) {
        for (Mode mode : choices) if (mode.id.equals(savedId)) return mode;
        return choices.get(0);
    }
}
