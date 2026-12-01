package com.miaoweiwei.flowcast;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

public final class TvMediaStateTest {
    static DataInputStream packet(long photoId, int imageLength, byte[] image) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        DataOutputStream out = new DataOutputStream(bytes);
        out.writeLong(photoId);
        out.writeInt(imageLength);
        if (image != null) out.write(image);
        out.writeLong(0); out.writeInt(0); // no cover
        for (String text : new String[]{"歌", "艺人", "album", "https://media.test/movie.mp4"}) {
            byte[] utf8 = text.getBytes(StandardCharsets.UTF_8);
            out.writeInt(utf8.length); out.write(utf8);
        }
        out.writeLong(500); out.writeLong(9000);
        out.writeLong(27); out.writeLong(31);
        out.writeDouble(0.25); out.writeDouble(2); out.writeDouble(0);
        return new DataInputStream(new ByteArrayInputStream(bytes.toByteArray()));
    }

    public static void main(String[] args) throws Exception {
        byte[] jpeg = {1,2,3};
        TvMediaState first = TvMediaState.read(packet(7, 3, jpeg), true, null, null);
        assert first.audioActive && Arrays.equals(first.photo.bytes, jpeg) && first.photo.id == 7;
        assert "艺人".equals(first.artist) && first.videoId == 27 && first.seekSeconds == 2;
        assert first.seekTargetMs(10000) == 2000;
        first.seekRevision = 0;
        assert first.seekTargetMs(10000) == 2500;
        first.seekSeconds = Double.POSITIVE_INFINITY;
        first.seekRevision = 1;
        assert first.seekTargetMs(10000) == 0;
        TvMediaState next = TvMediaState.read(packet(7, -1, null), true, first.photo, first.cover);
        assert next.photo == first.photo;
        assert TvMediaState.read(packet(0, 0, null), false, next.photo, next.cover).photo == null;
        for (DataInputStream bad : new DataInputStream[]{packet(8, -1, null), packet(8, 8*1024*1024+1, null)}) {
            try {
                TvMediaState.read(bad, false, next.photo, next.cover);
                throw new AssertionError("Invalid image reference/size accepted");
            } catch (IOException expected) { }
        }
        byte[] large = new byte[40000];
        large[32768] = 9;
        DataInputStream chunks = new DataInputStream(new ByteArrayInputStream(large));
        TvMediaState.ImageTransfer transfer = new TvMediaState.ImageTransfer();
        transfer.read(chunks, 19, large.length, 0);
        try {
            transfer.take();
            throw new AssertionError("Incomplete artwork accepted");
        } catch (IOException expected) { }
        transfer.read(chunks, 19, large.length, 32768);
        TvMediaState.Artwork received = transfer.take();
        assert received.id == 19 && Arrays.equals(large, received.bytes);
        assert transfer.take() == null;
        System.out.println("PASS TV media: UTF-8, image reuse, teardown, seek state and allocation bound");
    }
}
