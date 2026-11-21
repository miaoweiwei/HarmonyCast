#ifndef FLOWCAST_TV_PIXEL_CONVERT_H
#define FLOWCAST_TV_PIXEL_CONVERT_H
#include <stddef.h>
#include <stdint.h>

static inline unsigned clamp(int value) {
    return value < 0 ? 0 : value > 255 ? 255 : (unsigned)value;
}

#ifdef __ARM_NEON
#include <arm_neon.h>

static inline uint8x8_t channel8(int32x4_t lo, int32x4_t hi) {
    return vqmovn_u16(vcombine_u16(vqrshrun_n_s32(lo, 8), vqrshrun_n_s32(hi, 8)));
}

static inline void convert_row8(uint8x8_t y, uint8x8_t u, uint8x8_t v, uint32_t *out, int rgba) {
    int16x8_t light = vreinterpretq_s16_u16(vsubl_u8(y, vdup_n_u8(16)));
    int16x8_t cb = vreinterpretq_s16_u16(vsubl_u8(u, vdup_n_u8(128)));
    int16x8_t cr = vreinterpretq_s16_u16(vsubl_u8(v, vdup_n_u8(128)));
    int32x4_t lo = vmull_n_s16(vget_low_s16(light), 298);
    int32x4_t hi = vmull_n_s16(vget_high_s16(light), 298);
    uint8x8_t red = channel8(vmlal_n_s16(lo, vget_low_s16(cr), 459),
                             vmlal_n_s16(hi, vget_high_s16(cr), 459));
    uint8x8_t blue = channel8(vmlal_n_s16(lo, vget_low_s16(cb), 541),
                              vmlal_n_s16(hi, vget_high_s16(cb), 541));
    lo = vmlsl_n_s16(lo, vget_low_s16(cb), 55);
    hi = vmlsl_n_s16(hi, vget_high_s16(cb), 55);
    uint8x8_t green = channel8(vmlsl_n_s16(lo, vget_low_s16(cr), 136),
                               vmlsl_n_s16(hi, vget_high_s16(cr), 136));
    uint8x8x4_t channels = {{rgba ? red : blue, green, rgba ? blue : red, vdup_n_u8(255)}};
    vst4_u8((uint8_t *)out, channels);
}
#endif

/* Coordinates are relative to the chosen crop in each NV12 plane. */
static inline void paint_nv12(const uint8_t *y_plane, const uint8_t *uv_plane, int stride,
                              int width, int height, uint32_t *destination, int out_stride,
                              int out_width, int out_height, int rgba) {
    for (int y = 0; y < out_height; ++y) {
        uint32_t *pixels = destination + (size_t)y * out_stride;
        const int source_y = y * height / out_height;
        const uint8_t *luma = y_plane + (size_t)source_y * stride;
        const uint8_t *chroma = uv_plane + (size_t)(source_y / 2) * stride;
        int x = 0, remainder = 0;
        const int step = width / out_width, fraction = width % out_width;
        int i = 0;
#ifdef __ARM_NEON
        // Native 1080p and 4K-to-1080p account for the sustained TV playback load.
        // Leave other ratios and the last partial vector to the same scalar kernel.
        if (fraction == 0 && (step == 1 || step == 2)) {
            const uint8x8_t u_idx = {0, 0, 2, 2, 4, 4, 6, 6};
            const uint8x8_t v_idx = {1, 1, 3, 3, 5, 5, 7, 7};
            for (; i + 8 <= out_width; i += 8, x += 8 * step, pixels += 8) {
                if (step == 2) {
                    uint8x8x2_t uv = vld2_u8(chroma + x);
                    convert_row8(vld2_u8(luma + x).val[0], uv.val[0], uv.val[1], pixels, rgba);
                } else {
                    uint8x8_t uv = vld1_u8(chroma + x);
                    convert_row8(vld1_u8(luma + x), vtbl1_u8(uv, u_idx), vtbl1_u8(uv, v_idx), pixels, rgba);
                }
            }
        }
#endif
        for (; i < out_width; ++i) {
            int light = 298 * ((int)luma[x] - 16) + 128;
            int u = (int)chroma[x & ~1] - 128, v = (int)chroma[x | 1] - 128;
            unsigned red = clamp((light + 459 * v) >> 8);
            unsigned blue = clamp((light + 541 * u) >> 8);
            *pixels++ = 0xff000000u | ((rgba ? blue : red) << 16) |
                (clamp((light - 55 * u - 136 * v) >> 8) << 8) | (rgba ? red : blue);
            x += step;
            remainder += fraction;
            if (remainder >= out_width) {
                remainder -= out_width;
                ++x;
            }
        }
    }
}

/* The decoder provides limited-range BT.709 NV12 with padded luma rows. */
static inline int convert_pixels_to(const uint8_t *source, int64_t source_size, uint32_t *pixels,
                          int pixel_count, int width, int height, int stride, int rows,
                          int out_width, int out_height, int out_stride, int rgba) {
    if (!source || !pixels || width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        out_width <= 0 || out_height <= 0 || out_width > width || out_height > height ||
        stride < ((width + 1) & ~1) || rows < height ||
        (int64_t)stride * ((int64_t)rows + (height + 1) / 2) > source_size ||
        out_stride < out_width || (int64_t)out_stride * out_height > pixel_count) return 0;
    paint_nv12(source, source + (size_t)rows * stride, stride, width, height, pixels, out_stride,
               out_width, out_height, rgba);
    return 1;
}

static inline int convert_pixels(const uint8_t *source, int64_t size, uint32_t *pixels, int count,
                                 int width, int height, int stride, int rows, int out_width, int out_height) {
    return convert_pixels_to(source, size, pixels, count, width, height, stride, rows,
                             out_width, out_height, out_width, 0);
}

#endif
