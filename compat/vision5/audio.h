#pragma once

#include <stdint.h>

// Implemented by the TV's framed loopback transport. PCM is interleaved s16le.
// The sender consumes data synchronously and must not call back into audio.
void tv_send_pcm(const uint8_t *data, int bytes, int sample_rate, int channels, uint64_t pts_ns);
void tv_send_audio_flush();
