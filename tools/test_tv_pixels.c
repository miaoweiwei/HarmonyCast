#include <assert.h>
#include <stdio.h>
#include "../compat/vision5/layer_frame.h"

int main(void) {
    // Two padded rows and a neutral chroma plane, then a red block on the right.
    const uint8_t nv12[] = {
        16, 32, 81, 81, 0, 0, 235, 200, 81, 81, 0, 0,
        128, 128, 90, 240, 0, 0
    };
    uint32_t full[8], scaled[2];
    assert(convert_pixels(nv12, sizeof(nv12), full, 8, 4, 2, 6, 2, 4, 2));
    assert(full[0] == 0xff000000 && full[4] == 0xffffffff);
    assert((full[2] & 0x00ff0000) == 0x00ff0000 && (full[2] & 255) < 8);
    assert(convert_pixels(nv12, sizeof(nv12), scaled, 2, 4, 2, 6, 2, 2, 1));
    assert(scaled[0] == full[0] && scaled[1] == full[2]);
    assert(!convert_pixels(nv12, 13, scaled, 2, 4, 2, 6, 2, 2, 1));
    assert(!convert_pixels(nv12, sizeof(nv12), scaled, 1, 4, 2, 6, 2, 2, 1));
    // Exercise complete ARM SIMD blocks and the odd tail in native and 2:1 paths.
    uint8_t pattern[36 * 3];
    for (size_t i = 0; i < sizeof(pattern); ++i) pattern[i] = (uint8_t)(i * 73);
    uint32_t result[68];
    for (int step = 1; step <= 2; ++step) {
        int out = 34 / step;
        assert(convert_pixels(pattern, sizeof(pattern), result, 68, 34, 2, 36, 2, out, 2));
        uint32_t rgba[72];
        for (int k = 0; k < 72; k++) rgba[k] = 0x71625348u;
        assert(convert_pixels_to(pattern, sizeof(pattern), rgba, 72, 34, 2, 36, 2, out, 2, out + 2, 1));
        assert(rgba[out] == 0x71625348u && rgba[out + 1] == 0x71625348u);
        assert(!convert_pixels_to(pattern, sizeof(pattern), rgba, 2 * out, 34, 2, 36, 2, out, 2, out + 2, 1));
        for (int y = 0; y < 2; ++y) for (int col = 0; col < out; ++col) {
            int x = col * step;
            uint8_t single[] = {pattern[y * 36 + x], 0, pattern[72 + (x & ~1)], pattern[72 + (x | 1)]};
            uint32_t expected;
            assert(convert_pixels(single, sizeof(single), &expected, 1, 1, 1, 2, 1, 1, 1));
            assert(result[y * out + col] == expected);
            uint32_t swapped = (expected & 0xff00ff00u) | ((expected & 255u) << 16) | ((expected >> 16) & 255u);
            assert(rgba[y * (out + 2) + col] == swapped);
        }
    }
    // The native plane fills the physical window. Fit must repaint both
    // letterbox bars, and crop must sample the middle of the source.
    uint8_t wide[8 * 3];
    for (int x = 0; x < 16; ++x) wide[x] = (uint8_t)(16 + (x % 8) * 24);
    for (int x = 16; x < 24; ++x) wide[x] = 128;
    uint32_t unscaled[16], layer[6 * 4];
    assert(convert_pixels(wide, sizeof(wide), unscaled, 16, 8, 2, 8, 2, 8, 2));
    for (int x = 0; x < 24; ++x) layer[x] = 0x1298u;
    assert(draw_layer_frame(wide, sizeof(wide), 8, 2, 8, 2, layer, 4, 4, 6, 0));
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x)
            assert(layer[y * 6 + x] == (y == 1 ? unscaled[2*x] : 0xff000000u));
        assert(layer[y * 6 + 4] == 0x1298u);
    }
    assert(draw_layer_frame(wide, sizeof(wide), 8, 2, 8, 2, layer, 4, 4, 6, 1));
    for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x)
        assert(layer[y*6+x] == unscaled[(y/2)*8+2+x/2]);
    assert(!draw_layer_frame(wide, sizeof(wide)-1, 8, 2, 8, 2, layer, 4, 4, 6, 1));
    assert(!draw_layer_frame(wide, sizeof(wide), 8, 2, 8, 2, layer, 4, 4, 3, 1));
    puts("PASS TV pixel conversion: NV12 stride, colors, downsampling, buffer bounds");
}
