package com.miaoweiwei.flowcast;

import java.nio.ByteBuffer;
import java.util.Locale;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.function.Consumer;
import java.util.function.LongConsumer;
import ohos.agp.colors.RgbColor;
import ohos.agp.components.Component;
import ohos.agp.components.ComponentContainer;
import ohos.agp.components.Image;
import ohos.agp.components.StackLayout;
import ohos.agp.components.Text;
import ohos.agp.components.VideoComponent;
import ohos.agp.components.element.ShapeElement;
import ohos.agp.utils.Color;
import ohos.agp.utils.LayoutAlignment;
import ohos.app.Context;
import ohos.media.image.ImageSource;
import ohos.media.image.PixelMap;
import ohos.media.image.common.ImageInfo;
import ohos.media.image.common.Size;

/** Standalone AirPlay media. The UI dispatcher owns the native player and displayed PixelMap. */
final class TvMediaView {
    private static final int MATCH = ComponentContainer.LayoutConfig.MATCH_PARENT;
    private final Context context;
    private final StackLayout layer;
    private final Image image;
    private final Text caption;
    private final Consumer<byte[]> send;
    private final LongConsumer finish;
    private final int screenWidth, screenHeight;
    private final ThreadPoolExecutor images = new ThreadPoolExecutor(1, 1, 0, TimeUnit.SECONDS,
        new ArrayBlockingQueue<>(1), new ThreadPoolExecutor.DiscardOldestPolicy());
    private volatile TvMediaState.Artwork wanted;
    private PixelMap displayed;
    private TvMediaState state = new TvMediaState();
    private VideoComponent player;
    private boolean prepared, muted;
    private long lastSeek = -1;

    TvMediaView(Context context, StackLayout root, int width, int height, Consumer<byte[]> send, LongConsumer finish) {
        this.context = context;
        this.send = send;
        this.finish = finish;
        screenWidth = width;
        screenHeight = height;
        layer = new StackLayout(context);
        layer.setVisibility(Component.HIDE);
        ShapeElement background = new ShapeElement();
        background.setRgbColor(RgbColor.fromArgbInt(0xff000000));
        layer.setBackground(background);
        root.addComponent(layer, new StackLayout.LayoutConfig(MATCH, MATCH));
        image = new Image(context);
        image.setScaleMode(Image.ScaleMode.ZOOM_CENTER);
        layer.addComponent(image, new StackLayout.LayoutConfig(MATCH, MATCH));
        caption = new Text(context);
        caption.setTextColor(Color.WHITE);
        caption.setTextSize(Math.max(20, height / 28));
        caption.setMultipleLine(true);
        int padding = Math.max(16, width / 32);
        caption.setPadding(padding, padding / 2, padding, padding / 2);
        ShapeElement shade = new ShapeElement();
        shade.setRgbColor(RgbColor.fromArgbInt(0xcc131521));
        caption.setBackground(shade);
        layer.addComponent(caption, new StackLayout.LayoutConfig(MATCH, ComponentContainer.LayoutConfig.MATCH_CONTENT,
            LayoutAlignment.BOTTOM));
    }

    boolean active() { return state.active(); }

    void apply(TvMediaState next) {
        boolean changedVideo = next.videoId != state.videoId;
        long priorSeek = state.seekRevision;
        double priorRate = state.rate;
        state = next;
        if (changedVideo) releasePlayer();
        layer.setVisibility(next.active() ? Component.VISIBLE : Component.HIDE);
        TvMediaState.Artwork art = next.videoId != 0 ? null : next.photo != null ? next.photo : next.cover;
        updateArt(next.active() ? art : null);
        boolean music = next.audioActive && next.photo == null && next.videoId == 0;
        caption.setVisibility(music ? Component.VISIBLE : Component.HIDE);
        if (music) caption.setText(musicCaption(next));
        if (changedVideo && next.videoId != 0) openVideo(next);
        else if (prepared && (priorSeek != next.seekRevision || priorRate != next.rate)) applyControls();
    }

    private static String musicCaption(TvMediaState s) {
        StringBuilder text = new StringBuilder(s.title.isEmpty() ? "正在播放音乐" : s.title);
        if (!s.artist.isEmpty()) text.append("\n").append(s.artist);
        if (!s.album.isEmpty()) text.append("\n").append(s.album);
        if (s.positionMs >= 0 && s.durationMs > 0) {
            text.append("\n").append(clock(s.positionMs)).append(" / ").append(clock(s.durationMs));
        }
        return text.toString();
    }

    private static String clock(long ms) {
        return String.format(Locale.ROOT, "%d:%02d", ms / 60000, ms / 1000 % 60);
    }

    private void updateArt(TvMediaState.Artwork art) {
        if (art == wanted) return;
        wanted = art;
        images.getQueue().clear();
        setImage(null);
        if (art == null) return;
        images.execute(() -> {
            if (wanted != art) return;
            PixelMap pixels = decode(art.bytes);
            context.getUITaskDispatcher().asyncDispatch(() -> {
                if (wanted == art) {
                    setImage(pixels);
                    if (pixels == null && state.photo == art) {
                        caption.setText("无法显示这张照片");
                        caption.setVisibility(Component.VISIBLE);
                    }
                } else if (pixels != null) pixels.release();
            });
        });
    }

    private PixelMap decode(byte[] data) {
        ImageSource source = null;
        try {
            source = ImageSource.create(data, new ImageSource.SourceOptions());
            if (source == null) return null;
            ImageInfo info = source.getImageInfo();
            if (info == null || info.size == null) return null;
            int w = info.size.width, h = info.size.height;
            if (w <= 0 || h <= 0 || (long) w * h > 16777216L) return null;
            double scale = Math.min(1.0, Math.min((double) screenWidth / w, (double) screenHeight / h));
            ImageSource.DecodingOptions options = new ImageSource.DecodingOptions();
            options.desiredSize = new Size(Math.max(1, (int) (w * scale)), Math.max(1, (int) (h * scale)));
            return source.createPixelmap(options);
        } catch (RuntimeException | LinkageError unsupported) {
            return null;
        } finally {
            if (source != null) source.release();
        }
    }

    private void setImage(PixelMap next) {
        if (displayed == next) return;
        image.setPixelMap(next);
        if (displayed != null) displayed.release();
        displayed = next;
    }

    private void openVideo(TvMediaState s) {
        try {
            VideoComponent current = new VideoComponent(context);
            player = current;
            layer.addComponent(current, new StackLayout.LayoutConfig(MATCH, MATCH));
            current.setDefaultMediaControllerDisabled(true);
            current.setPreloadObserver(() -> context.getUITaskDispatcher().asyncDispatch(() -> {
                if (current != player) return;
                prepared = true;
                applyControls();
                report();
            }));
            current.setErrorObserver((type, extra) -> {
                context.getUITaskDispatcher().asyncDispatch(() -> end(current));
                return true;
            });
            current.setPlayBackFinishedObserver(() -> context.getUITaskDispatcher().asyncDispatch(() -> end(current)));
            current.setVolume(muted ? 0f : 1f);
            current.setSource(s.url);
        } catch (RuntimeException | LinkageError failure) {
            finish.accept(s.videoId);
            releasePlayer();
        }
    }

    private void applyControls() {
        try {
            if (lastSeek != state.seekRevision) {
                int target = state.seekTargetMs(player.getDuration());
                if (target > 0 || state.seekRevision != 0) player.seekToTime(target);
                lastSeek = state.seekRevision;
            }
            if (state.rate > 0) player.play();
            else player.pause();
        } catch (RuntimeException failure) { end(player); }
    }

    void report() {
        if (player == null) return;
        try {
            double position = prepared ? Math.max(0, player.getCurrentTime()) / 1000.0 : 0;
            double duration = prepared ? Math.max(0, player.getDuration()) / 1000.0 : 0;
            double rate = prepared && player.isNowPlaying() ? 1 : 0;
            send.accept(ByteBuffer.allocate(40).putInt(8).putLong(state.videoId).putDouble(position)
                .putDouble(duration).putDouble(rate).putInt(prepared ? 1 : 0).array());
        } catch (RuntimeException failure) { end(player); }
    }

    void setMuted(boolean value) {
        muted = value;
        if (player != null) player.setVolume(muted ? 0f : 1f);
    }

    private void end(VideoComponent current) {
        if (current == null || current != player) return;
        finish.accept(state.videoId);
        releasePlayer();
    }

    private void releasePlayer() {
        VideoComponent previous = player;
        player = null;
        prepared = false;
        lastSeek = -1;
        if (previous == null) return;
        try { previous.release(); }
        finally { layer.removeComponent(previous); }
    }

    void clear() { apply(new TvMediaState()); }
    void close() { clear(); images.shutdownNow(); }
}
