/* HarmonyCast - HarmonyOS AirPlay receiver
 * Video decoder: OH_VideoDecoder hardware decode rendered into an XComponent surface.
 * GPL-3.0-or-later
 */
#ifndef HARMONYCAST_VIDEO_DECODER_H
#define HARMONYCAST_VIDEO_DECODER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Attach the native window we decode into. The decoder takes ownership of it. */
int video_decoder_set_surface(void *native_window);

/* Convenience: build a native window from an OH_NativeWindow surface id and attach it. */
int video_decoder_attach_surface_id(uint64_t surface_id);

/* Configure the codec for the stream the sender announced. */
int video_decoder_configure(int width, int height, int fps, int is_h265);

/* Push one Annex-B NAL unit. presentation_ns is used as the buffer PTS. */
int video_decoder_submit(const unsigned char *data, int len, int is_h265,
                         uint64_t presentation_ns);

void video_decoder_flush(void);
void video_decoder_pause(void);
void video_decoder_resume(void);
void video_decoder_destroy(void);

void video_decoder_get_stats(int *decoded, int *width, int *height, int *codec);

#ifdef __cplusplus
}
#endif

#endif /* HARMONYCAST_VIDEO_DECODER_H */
