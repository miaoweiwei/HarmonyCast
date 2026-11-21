package com.miaoweiwei.flowcast;

import java.nio.ByteBuffer;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;

/** Run with -ea. The producer bursts while a simulated renderer is still reading its first frame. */
public final class TvLatestFramesTest {
    private static ByteBuffer input(int value) {
        ByteBuffer bytes = ByteBuffer.allocate(16);
        for (int i = 3; i < 9; i++) bytes.put(i, (byte) value);
        bytes.position(3);
        bytes.limit(9);
        return bytes;
    }

    private static void check(TvLatestFrames.Frame frame, int value) {
        assert frame != null && frame.data.isDirect();
        assert frame.width == 2 && frame.height == 2 && frame.stride == 2 && frame.rows == 2;
        assert frame.data.remaining() == 6;
        for (int i = 0; i < 6; i++) assert (frame.data.get(i) & 255) == value;
    }

    public static void main(String[] args) throws Exception {
        if (!TvLatestFramesTest.class.desiredAssertionStatus()) throw new IllegalStateException("Run with -ea");
        TvLatestFrames q = new TvLatestFrames();
        assert !q.requestRedraw();
        ByteBuffer first = input(1);
        assert q.offer(first, 2, 2, 2, 2);
        first.put(3, (byte) 99); // Codec reuses its storage immediately after onReadBuffer returns.

        CountDownLatch drawing = new CountDownLatch(1);
        CountDownLatch next = new CountDownLatch(1);
        AtomicReference<Throwable> failure = new AtomicReference<>();
        AtomicInteger rendered = new AtomicInteger();
        Thread renderer = new Thread(() -> {
            try {
                TvLatestFrames.Frame held = q.take();
                check(held, 1);
                drawing.countDown();
                if (!next.await(5, TimeUnit.SECONDS)) throw new AssertionError("Producer did not finish");
                check(held, 1);
                rendered.incrementAndGet();
                TvLatestFrames.Frame newest = q.take();
                assert newest != held;
                check(newest, 101);
                rendered.incrementAndGet();
                assert q.take() == null;
            } catch (Throwable problem) {
                failure.set(problem);
                drawing.countDown();
            }
        });
        renderer.start();
        if (!drawing.await(5, TimeUnit.SECONDS)) throw new AssertionError("Renderer did not start");

        for (int i = 2; i <= 101; i++) assert !q.offer(input(i), 2, 2, 2, 2);
        assert !q.requestRedraw(); // Latest pending frame satisfies the menu/surface repaint.
        next.countDown();
        renderer.join();
        if (failure.get() != null) throw new AssertionError(failure.get());
        assert rendered.get() == 2;
        long[] counts = q.counts();
        assert counts[0] == 101 && counts[1] == 99;

        assert q.requestRedraw(); // Decoder has gone idle. Opening the menu reuses the final complete image.
        check(q.take(), 101);
        assert q.take() == null;
        assert q.offer(input(102), 2, 2, 2, 2);
        TvLatestFrames.Frame oldSurfaceFrame = q.take();
        assert !q.offer(input(103), 2, 2, 2, 2);
        q.close();
        check(oldSurfaceFrame, 102); // An in-flight render keeps sole, valid ownership during shutdown.
        assert q.take() == null && !q.requestRedraw() && !q.offer(input(104), 2, 2, 2, 2);
        TvLatestFrames replacement = new TvLatestFrames();
        assert replacement.offer(input(1), 2, 2, 2, 2);
        check(replacement.take(), 1);
        System.out.println("PASS producer overwrite, two-slot ownership, no historical backlog, coalesced redraw, teardown");
    }
}
