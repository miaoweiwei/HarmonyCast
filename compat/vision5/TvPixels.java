package com.miaoweiwei.flowcast;

import java.io.IOException;
import java.nio.ByteBuffer;
import ohos.media.image.PixelMap;
import ohos.media.image.common.AlphaType;
import ohos.media.image.common.PixelFormat;
import ohos.media.image.common.Size;

/** Downsample decoded NV12 before allocating the TV's drawable ARGB image. */
final class TvPixels {
    private ByteBuffer frame;
    private int[] pixels;
    private boolean directMap = true;
    private volatile String path = "waiting";

    String presentationPath() { return path; }
    private static PixelFormat nativeMapFormat() {
        // The API 8 stub omits RGBA_8888 on some SDK releases. The Vision
        // runtime exposes it. The native image API verifies the allocation.
        for (PixelFormat format : PixelFormat.values()) {
            if ("RGBA_8888".equals(format.name())) return format;
        }
        return PixelFormat.UNKNOWN;
    }

    private final PixelFormat mapFormat = nativeMapFormat();
    private static native boolean convertMap(ByteBuffer direct, PixelMap map,
        int width, int height, int stride, int rows, int outWidth, int outHeight);

    private static native boolean convert(ByteBuffer direct, byte[] copied, int[] target,
        int width, int height, int stride, int rows, int outWidth, int outHeight);

    static ByteBuffer decodedRange(ByteBuffer input, int width, int height, int stride, int rows)
            throws IOException {
        if (input == null || width < 1 || height < 1 || width > 4096 || height > 4096
                || rows < height || stride < ((width + 1) & ~1)) {
            throw new IOException("电视解码器输出尺寸无效");
        }
        long bytes = (long) stride * ((long) rows + (height + 1) / 2);
        if (bytes > input.remaining()) throw new IOException("电视解码器输出缓冲区不完整");
        ByteBuffer view = input.duplicate();
        view.limit(view.position() + (int) bytes);
        return view;
    }

    // The existing high-resolution path owns one staging buffer until its worker finishes.
    ByteBuffer copyDecodedFrame(ByteBuffer source) {
        int count = source.remaining();
        if (frame == null || frame.capacity() < count) frame = ByteBuffer.allocateDirect(count);
        frame.clear();
        frame.put(source);
        frame.flip();
        return frame;
    }

    PixelMap toPixelMap(ByteBuffer input, int width, int height, int stride, int rows,
                       int screenWidth, int screenHeight) throws IOException {
        double scale = Math.min(1.0, Math.min((double) screenWidth / width, (double) screenHeight / height));
        int outWidth = Math.max(1, (int) Math.round(width * scale));
        int outHeight = Math.max(1, (int) Math.round(height * scale));
        PixelMap.InitializationOptions options = new PixelMap.InitializationOptions();
        options.size = new Size(outWidth, outHeight);
        options.alphaType = AlphaType.OPAQUE;
        if (directMap) {
            // The Vision's default PixelMap format is RGBA. Check the actual
            // layout in native code before writing into the image.
            options.editable = true;
            options.pixelFormat = mapFormat;
            PixelMap map = null;
            boolean written = false;
            try {
                map = PixelMap.create(options);
                written = map != null && convertMap(input, map, width, height, stride, rows, outWidth, outHeight);
                if (written) {
                    path = "nativePixelMap";
                    return map;
                }
            } catch (RuntimeException | LinkageError unavailable) {
                // Firmware may expose the Java factory without supporting an
                // empty editable allocation or the native pixel access API.
            } finally {
                if (!written && map != null) map.release();
            }
            directMap = false;
            path = "pixelArray";
        }
        if (pixels == null || pixels.length != outWidth * outHeight) pixels = new int[outWidth * outHeight];
        if (!convert(input, null, pixels, width, height, stride, rows, outWidth, outHeight))
            throw new IOException("电视解码器输出缓冲区无效");
        options.editable = false;
        options.pixelFormat = PixelFormat.ARGB_8888;
        return PixelMap.create(pixels, options);
    }
}
