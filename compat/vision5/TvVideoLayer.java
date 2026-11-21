package com.miaoweiwei.flowcast;

import java.nio.ByteBuffer;
import java.util.concurrent.atomic.AtomicInteger;
import ohos.agp.components.Component;
import ohos.agp.components.surfaceprovider.SurfaceProvider;
import ohos.agp.graphics.Surface;
import ohos.agp.graphics.SurfaceOps;
import ohos.app.Context;

/** Fullscreen video plane. Menus always use the AGP Image in the activity. */
final class TvVideoLayer extends SurfaceProvider implements SurfaceOps.Callback {
    private final Context context;
    private final Runnable redraw;
    private final AtomicInteger frames = new AtomicInteger();
    private long window;
    private boolean wanted;
    private boolean disabled;
    private boolean drew;
    private int generation;

    private static native long open(Surface surface);
    private static native void retain(long window);
    private static native void release(long window);
    private static native boolean post(long window, ByteBuffer input, int w, int h, int stride, int rows, boolean fill);

    TvVideoLayer(Context context, Runnable redraw) {
        super(context);
        this.context = context;
        this.redraw = redraw;
        setFocusable(Component.FOCUS_DISABLE);
        pinToZTop(true);
        setVisibility(Component.HIDE);
        getSurfaceOps().ifPresent(ops -> ops.addCallback(this));
    }

    synchronized void setShown(boolean show) {
        if (wanted == show) return;
        wanted = show;
        generation++;
        drew = false;
        if (!show || disabled) {
            detach();
            setVisibility(Component.HIDE);
            return;
        }
        int attempt = generation;
        setVisibility(Component.VISIBLE);
        // A missing Surface callback must not leave an opaque unpainted plane
        // above an otherwise healthy Image fallback.
        context.getUITaskDispatcher().delayDispatch(() -> {
            synchronized (this) {
                if (generation == attempt && wanted && !drew) disable();
            }
        }, 1200);
    }

    @Override public synchronized void surfaceCreated(SurfaceOps ops) {
        if (!wanted || disabled) return;
        detach();
        try {
            window = open(ops.getSurface());
        } catch (RuntimeException | LinkageError unavailable) {
            window = 0;
        }
        if (window == 0) disable();
        else redraw.run();
    }

    @Override public synchronized void surfaceChanged(SurfaceOps ops, int format, int width, int height) {
        if (wanted && !disabled && window != 0) redraw.run();
    }

    @Override public synchronized void surfaceDestroyed(SurfaceOps ops) {
        detach();
    }

    private void detach() {
        if (window != 0) release(window);
        window = 0;
    }

    private void disable() {
        disabled = true;
        detach();
        setVisibility(Component.HIDE);
        redraw.run();
    }

    boolean draw(ByteBuffer nv12, int width, int height, int stride, int rows, boolean fill) {
        long target;
        synchronized (this) {
            if (!wanted || disabled || window == 0) return false;
            target = window;
            retain(target);
        }
        boolean painted;
        try {
            painted = post(target, nv12, width, height, stride, rows, fill);
        } finally {
            release(target);
        }
        synchronized (this) {
            if (target != window || !wanted) return false;
            if (painted) {
                frames.incrementAndGet();
                drew = true;
                return true;
            }
            int failedGeneration = generation;
            context.getUITaskDispatcher().asyncDispatch(() -> {
                synchronized (this) {
                    if (generation == failedGeneration && wanted) disable();
                }
            });
            return false;
        }
    }

    int presented() { return frames.get(); }

    void resetCount() { frames.set(0); }

    synchronized void dispose() {
        wanted = false;
        disabled = true;
        generation++;
        detach();
        getSurfaceOps().ifPresent(ops -> ops.removeCallback(this));
        setVisibility(Component.HIDE);
    }
}
