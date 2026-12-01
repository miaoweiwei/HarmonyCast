package com.miaoweiwei.flowcast;

import ohos.media.codec.CodecDescription;
import ohos.media.codec.CodecDescriptionList;
import ohos.media.common.Format;

final class TvAvcProbe implements TvDisplayModes.DecoderProbe {
    private CodecDescriptionList codecs;

    @Override public boolean supports(int width, int height, int fps) {
        try {
            if (codecs == null) codecs = new CodecDescriptionList();
            Format format = new Format();
            format.putStringValue(Format.MIME, Format.VIDEO_AVC);
            format.putIntValue(Format.WIDTH, width);
            format.putIntValue(Format.HEIGHT, height);
            format.putIntValue(Format.FRAME_RATE, fps);
            for (CodecDescription codec : codecs.findDecoder(format)) {
                if (!codec.isSoftware() && !codec.getName().endsWith(".secure")) return true;
            }
        } catch (RuntimeException | LinkageError ignored) { }
        return false;
    }
}
