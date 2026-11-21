package com.miaoweiwei.flowcast;

import java.util.ArrayDeque;
import ohos.media.audio.AudioRenderer;
import ohos.media.audio.AudioRendererInfo;
import ohos.media.audio.AudioStreamInfo;
import ohos.hiviewdfx.HiLog;
import ohos.hiviewdfx.HiLogLabel;

/** An API 8 streaming renderer. Only its playback thread calls into the audio driver. */
final class TvAudio {
    private static final HiLogLabel LOG = new HiLogLabel(HiLog.LOG_APP, 0, "FlowCastTVAudio");
    private static final class Chunk {
        final byte[] pcm;
        final int rate;
        final int channels;

        Chunk(byte[] pcm, int rate, int channels) {
            this.pcm = pcm;
            this.rate = rate;
            this.channels = channels;
        }
    }

    private final ArrayDeque<Chunk> queue = new ArrayDeque<>();
    private int queuedBytes;
    private boolean enabled = true;
    private boolean reset;
    private Thread worker;

    synchronized void push(byte[] pcm, int rate, int channels) {
        if (!enabled || pcm == null || pcm.length == 0 || pcm.length > 16384
                || (channels != 1 && channels != 2) || pcm.length % (2 * channels) != 0
                || (rate != 44100 && rate != 48000)) return;

        // About 160 ms at the current sample rate. Drop the oldest audio on a burst.
        int limit = rate * channels * 2 * 160 / 1000;
        while (!queue.isEmpty() && queuedBytes + pcm.length > limit) {
            queuedBytes -= queue.removeFirst().pcm.length;
        }
        queuedBytes += pcm.length;
        queue.addLast(new Chunk(pcm, rate, channels));
        if (worker == null) {
            worker = new Thread(this::play, "FlowCast-audio");
            worker.start();
        }
        notifyAll();
    }

    synchronized void setEnabled(boolean value) {
        if (enabled != value) {
            enabled = value;
            flush();
        }
    }

    synchronized void flush() {
        queue.clear();
        queuedBytes = 0;
        reset = true;
        notifyAll();
    }

    synchronized void close() {
        worker = null;
        flush();
    }

    private static AudioRenderer open(int rate, int channels) {
        AudioStreamInfo.ChannelMask mask = channels == 1
                ? AudioStreamInfo.ChannelMask.CHANNEL_OUT_MONO
                : AudioStreamInfo.ChannelMask.CHANNEL_OUT_STEREO;
        AudioStreamInfo.EncodingFormat encoding = AudioStreamInfo.EncodingFormat.ENCODING_PCM_16BIT;
        int bytes = AudioRenderer.getMinBufferSize(rate, encoding, mask);
        if (bytes <= 0) throw new IllegalStateException("Invalid minimum audio buffer " + bytes);
        AudioStreamInfo stream = new AudioStreamInfo.Builder().sampleRate(rate)
                .channelMask(mask).encodingFormat(encoding)
                .contentType(AudioStreamInfo.ContentType.CONTENT_TYPE_MOVIE)
                .streamUsage(AudioStreamInfo.StreamUsage.STREAM_USAGE_MEDIA).build();
        AudioRendererInfo info = new AudioRendererInfo.Builder().audioStreamInfo(stream)
                .bufferSizeInBytes(bytes).build();
        AudioRenderer output = new AudioRenderer(info, AudioRenderer.PlayMode.MODE_STREAM);
        if (output.start()) return output;
        output.release();
        throw new IllegalStateException("AudioRenderer start failed");
    }

    private static void release(AudioRenderer output) {
        if (output == null) return;
        try {
            // stop() alone may let the device finish playing the previously queued samples.
            output.pause();
            output.flush();
        } finally {
            output.release();
        }
    }

    private void play() {
        Thread self = Thread.currentThread();
        AudioRenderer output = null;
        int currentRate = 0;
        int currentChannels = 0;
        long retryAfter = System.nanoTime();
        try {
            while (true) {
                Chunk next;
                boolean discard;
                synchronized (this) {
                    while (self == worker && queue.isEmpty() && !reset) wait();
                    if (self != worker) return;
                    discard = reset;
                    reset = false;
                    next = queue.pollFirst();
                    if (next != null) queuedBytes -= next.pcm.length;
                }
                if (discard || (next != null && (currentRate != next.rate || currentChannels != next.channels))) {
                    release(output);
                    output = null;
                }
                if (next == null || System.nanoTime() - retryAfter < 0) continue;
                try {
                    if (output == null) {
                        output = open(next.rate, next.channels);
                        currentRate = next.rate;
                        currentChannels = next.channels;
                        HiLog.info(LOG, "AudioRenderer started %{public}d Hz %{public}d ch", currentRate, currentChannels);
                    }
                    // Opening the driver can take long enough for a mute, flush or disconnect.
                    synchronized (this) {
                        if (worker != self || reset || !enabled) continue;
                    }
                    if (!output.write(next.pcm, 0, next.pcm.length)) {
                        throw new IllegalStateException("AudioRenderer write failed");
                    }
                } catch (RuntimeException error) {
                    HiLog.error(LOG, "Playback failed: %{public}s", error.toString());
                    release(output);
                    output = null;
                    retryAfter = System.nanoTime() + 250000000L;
                }
            }
        } catch (InterruptedException interrupted) {
            self.interrupt();
        } finally {
            synchronized (this) {
                if (worker == self) worker = null;
            }
            release(output);
        }
    }
}
