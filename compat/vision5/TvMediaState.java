package com.miaoweiwei.flowcast;

import java.io.DataInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** Immutable after the bridge reader publishes this revision to the UI. */
final class TvMediaState {
    private static final int CHUNK_BYTES = 32768;
    private static final int MAX_IMAGE_BYTES = 8 * 1024 * 1024;
    static final class Artwork {
        final long id;
        final byte[] bytes;
        Artwork(long id, byte[] bytes) { this.id = id; this.bytes = bytes; }
    }

    static final class ImageTransfer {
        private Artwork image;
        private int offset;

        void read(DataInputStream in, long id, int size, int start) throws IOException {
            if (id == 0 || size <= CHUNK_BYTES || size > MAX_IMAGE_BYTES || start != offset || start >= size) {
                throw new IOException("无效的图片分块");
            }
            if (image == null) image = new Artwork(id, new byte[size]);
            if (image.id != id || image.bytes.length != size) throw new IOException("图片分块不匹配");
            int length = Math.min(CHUNK_BYTES, size - start);
            in.readFully(image.bytes, start, length);
            offset += length;
        }

        Artwork take() throws IOException {
            if (image != null && offset != image.bytes.length) throw new IOException("图片分块不完整");
            Artwork result = image;
            image = null;
            offset = 0;
            return result;
        }
    }

    boolean audioActive;
    Artwork photo, cover;
    String title = "", artist = "", album = "", url = "";
    long positionMs, durationMs, videoId, seekRevision;
    double startFraction, seekSeconds, rate;

    static TvMediaState read(DataInputStream in, boolean audio, Artwork photo, Artwork cover) throws IOException {
        TvMediaState s = new TvMediaState();
        s.audioActive = audio;
        s.photo = readArtwork(in, photo);
        s.cover = readArtwork(in, cover);
        s.title = readText(in, 1024);
        s.artist = readText(in, 1024);
        s.album = readText(in, 1024);
        s.url = readText(in, 4096);
        s.positionMs = in.readLong();
        s.durationMs = in.readLong();
        s.videoId = in.readLong();
        s.seekRevision = in.readLong();
        s.startFraction = in.readDouble();
        s.seekSeconds = in.readDouble();
        s.rate = in.readDouble();
        return s;
    }

    private static Artwork readArtwork(DataInputStream in, Artwork previous) throws IOException {
        long id = in.readLong();
        int size = in.readInt();
        if (id == 0 && size == 0) return null;
        if (size == -1 && previous != null && previous.id == id) return previous;
        if (id == 0 || size <= 0 || size > CHUNK_BYTES) throw new IOException("无效的图片数据");
        byte[] bytes = new byte[size];
        in.readFully(bytes);
        return new Artwork(id, bytes);
    }

    private static String readText(DataInputStream in, int limit) throws IOException {
        int size = in.readInt();
        if (size < 0 || size > limit) throw new IOException("媒体字段过长");
        byte[] bytes = new byte[size];
        in.readFully(bytes);
        return new String(bytes, StandardCharsets.UTF_8);
    }

    int seekTargetMs(int duration) {
        double target = seekRevision != 0 ? seekSeconds * 1000.0 : startFraction * Math.max(0, duration);
        if (!Double.isFinite(target) || target <= 0) return 0;
        return (int) Math.min(target, duration > 0 ? duration : Integer.MAX_VALUE);
    }

    boolean active() { return photo != null || videoId != 0 || audioActive; }
}
