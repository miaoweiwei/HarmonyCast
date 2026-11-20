#ifndef HC_DISPLAY_PROFILE_H
#define HC_DISPLAY_PROFILE_H
#include <stdint.h>
/* Native AirPlay compatibility: high-resolution profiles use at most 30 fps.
 * Count pixels so a rotated 1080p profile retains its configured frame rate.
 * Never raise a caller's lower limit; zero means the normal 60 fps default. */
static inline unsigned hc_display_fps(unsigned width, unsigned height, unsigned configured) {
    unsigned fps = configured ? configured : 60;
    return (uint64_t)width * height > (uint64_t)1920 * 1080 && fps > 30 ? 30 : fps;
}
#endif
