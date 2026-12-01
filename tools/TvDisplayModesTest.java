package com.miaoweiwei.flowcast;

public final class TvDisplayModesTest {
    private static void expectMode(TvDisplayModes modes, String id, int width, int height, int fps, int serviceFps) {
        TvDisplayModes.Mode selected = modes.resolve(id);
        assert selected.id.equals(id) : "Missing mode " + id;
        assert selected.width == width && selected.height == height : "Wrong size for " + id;
        assert selected.fps == fps : "Wrong fps for " + id;
        assert modes.serviceFps(selected) == serviceFps : "Unsafe service cap for " + id;
    }

    public static void main(String[] args) {
        TvDisplayModes mixed = TvDisplayModes.detect(1920, 1080, 60f,
            (w, h, fps) -> fps == 30 || (w == 1280 && h == 720));
        expectMode(mixed, "smooth", 1280, 720, 60, 60);
        expectMode(mixed, "auto", 3840, 2160, 30, 30);
        expectMode(mixed, "1080p", 1920, 1080, 30, 30);
        expectMode(mixed, "720p", 1280, 720, 30, 30);
        assert mixed.resolve("removed").id.equals("auto");

        TvDisplayModes full = TvDisplayModes.detect(3840, 2160, 59.94f, (w, h, fps) -> true);
        expectMode(full, "smooth", 1920, 1080, 60, 60);
        expectMode(full, "screen", 3840, 2160, 30, 60);
        expectMode(full, "4k", 3840, 2160, 30, 60);

        TvDisplayModes slowPanel = TvDisplayModes.detect(3840, 2160, 50f, (w, h, fps) -> true);
        expectMode(slowPanel, "smooth", 1920, 1080, 30, 30);

        TvDisplayModes highOnly = TvDisplayModes.detect(3840, 2160, 60f, (w, h, fps) -> h > 1080);
        expectMode(highOnly, "smooth", 2560, 1440, 30, 30);

        TvDisplayModes noProbes = TvDisplayModes.detect(3840, 2160, 60f, (w, h, fps) -> false);
        expectMode(noProbes, "smooth", 1280, 720, 30, 30);
        expectMode(noProbes, "auto", 1280, 720, 30, 30);
    }
}
