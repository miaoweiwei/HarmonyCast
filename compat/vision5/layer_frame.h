#ifndef FLOWCAST_TV_LAYER_FRAME_H
#define FLOWCAST_TV_LAYER_FRAME_H
#include "pixel_convert.h"

static inline int draw_layer_frame(const uint8_t *source, int64_t size, int w, int h, int stride,
                                   int rows, uint32_t *output, int ow, int oh, int pitch, int fill) {
    if (!source || !output || w < 1 || h < 1 || w > 4096 || h > 4096 ||
        stride < ((w + 1) & ~1) || rows < h || (int64_t)stride * ((int64_t)rows + (h + 1) / 2) > size ||
        ow < 1 || oh < 1 || ow > 8192 || oh > 8192 || pitch < ow || pitch > 8192) return 0;
    int sw = w, sh = h, dw = ow, dh = oh;
    if ((int64_t)w * oh > (int64_t)ow * h) {
        if (fill) sw = (int)((int64_t)h * ow / oh);
        else dh = (int)((int64_t)h * ow / w);
    } else {
        if (fill) sh = (int)((int64_t)w * oh / ow);
        else dw = (int)((int64_t)w * oh / h);
    }
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    int dx = (ow - dw) / 2, dy = (oh - dh) / 2;
    int sx = ((w - sw) / 2) & ~1, sy = ((h - sh) / 2) & ~1;
    if (dw != ow || dh != oh) {
        for (int y = 0; y < oh; y++) {
            uint32_t *row = output + (size_t)y * pitch;
            if (y < dy || y >= dy + dh) {
                for (int x = 0; x < ow; x++) row[x] = 0xff000000u;
            } else {
                for (int x = 0; x < dx; x++) row[x] = 0xff000000u;
                for (int x = dx + dw; x < ow; x++) row[x] = 0xff000000u;
            }
        }
    }
    const uint8_t *luma = source + (size_t)sy * stride + sx;
    const uint8_t *chroma = source + ((size_t)rows + sy / 2) * stride + sx;
    paint_nv12(luma, chroma, stride, sw, sh, output + (size_t)dy * pitch + dx, pitch, dw, dh, 1);
    return 1;
}
#endif
