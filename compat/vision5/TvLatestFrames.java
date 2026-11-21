package com.miaoweiwei.flowcast;

import java.nio.ByteBuffer;

/** One producer copies codec-owned frames. One presentation worker consumes the latest complete frame. */
final class TvLatestFrames {
    static final class Frame {
        ByteBuffer data;
        int width, height, stride, rows;

        void copy(ByteBuffer range, int width, int height, int stride, int rows) {
            int bytes = range.remaining();
            if (data == null || data.capacity() < bytes) data = ByteBuffer.allocateDirect(bytes);
            data.clear();
            data.put(range);
            data.flip();
            this.width = width;
            this.height = height;
            this.stride = stride;
            this.rows = rows;
        }
    }

    private Frame current = new Frame(), waiting = new Frame();
    private boolean hasWaiting, redraw, scheduled, closed;
    private long accepted, replaced;

    // True transfers responsibility for starting the single worker to the caller.
    synchronized boolean offer(ByteBuffer range, int width, int height, int stride, int rows) {
        if (closed) return false;
        waiting.copy(range, width, height, stride, rows);
        if (hasWaiting) replaced++;
        accepted++;
        hasWaiting = true;
        return schedule();
    }

    synchronized boolean requestRedraw() {
        if (closed || (!hasWaiting && current.data == null)) return false;
        redraw = true;
        return schedule();
    }

    private boolean schedule() {
        if (scheduled) return false;
        scheduled = true;
        return true;
    }

    // This worker owns the returned slot until its next take(). Producers only write the other slot.
    synchronized Frame take() {
        if (!closed && (hasWaiting || redraw)) {
            if (hasWaiting) {
                Frame previous = current;
                current = waiting;
                waiting = previous;
            }
            hasWaiting = redraw = false;
            return current;
        }
        scheduled = false;
        return null;
    }

    synchronized long[] counts() { return new long[]{accepted, replaced}; }

    synchronized void close() {
        closed = true;
        current = waiting = null;
    }
}
