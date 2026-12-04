#include "render.h"
#include <pixman.h>
#include <stdlib.h>

static pixman_fixed_t fx(double v) { return pixman_double_to_fixed(v); }

bool render_paper(uint32_t *dst, int width, int height, int stride, const Image *img, PaperMode mode, uint32_t bg) {
    pixman_image_t *d = pixman_image_create_bits(PIXMAN_x8r8g8b8, width, height, dst, stride);
    if (!d) return false;
    pixman_color_t c = { (uint16_t)((bg >> 16 & 255) * 257), (uint16_t)((bg >> 8 & 255) * 257), (uint16_t)((bg & 255) * 257), 0xffff };
    pixman_rectangle16_t all = { 0, 0, (uint16_t)width, (uint16_t)height };
    pixman_image_fill_rectangles(PIXMAN_OP_SRC, d, &c, 1, &all);
    bool ok = true;
    if (img && img->px) {
        pixman_image_t *s = pixman_image_create_bits(PIXMAN_a8r8g8b8, (int)img->width, (int)img->height, img->px, (int)img->width * 4);
        ok = s != NULL;
        if (ok) {
            /* A transform takes a point of the window to a point of the picture: p_picture = (p_window - origin) / scale. */
            double scale = 1;
            if (mode == PAPER_FILL) {
                double sx = (double)width / img->width, sy = (double)height / img->height;
                scale = sx > sy ? sx : sy;
            }
            double ox = ((double)width - img->width * scale) / 2, oy = ((double)height - img->height * scale) / 2;
            pixman_transform_t t = { { { fx(1 / scale), 0, fx(-ox / scale) }, { 0, fx(1 / scale), fx(-oy / scale) }, { 0, 0, fx(1) } } };
            pixman_image_set_transform(s, &t);
            pixman_image_set_repeat(s, mode == PAPER_FILL ? PIXMAN_REPEAT_PAD : PIXMAN_REPEAT_NONE);
            if (scale < 0.75) {   /* making it much smaller: average what is under each pixel, or it is full of jagged lines */
                int n;
                pixman_fixed_t *p = pixman_filter_create_separable_convolution(&n, fx(1 / scale), fx(1 / scale), PIXMAN_KERNEL_IMPULSE,
                    PIXMAN_KERNEL_IMPULSE, PIXMAN_KERNEL_LANCZOS3, PIXMAN_KERNEL_LANCZOS3, 4, 4);
                if (p) {
                    pixman_image_set_filter(s, PIXMAN_FILTER_SEPARABLE_CONVOLUTION, p, n);
                    free(p);
                }
            } else {
                pixman_image_set_filter(s, scale == 1 ? PIXMAN_FILTER_NEAREST : PIXMAN_FILTER_BILINEAR, NULL, 0);
            }
            pixman_image_composite32(PIXMAN_OP_OVER, s, NULL, d, 0, 0, 0, 0, 0, 0, width, height);
            pixman_image_unref(s);
        }
    }
    pixman_image_unref(d);
    return ok;
}
