#define _GNU_SOURCE
#include "image.h"
#include "paper_tunables.h"
#include <stdio.h>
#include <fcntl.h>
#include <jpeglib.h>
#include <png.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <webp/decode.h>

static bool size_ok(uint64_t w, uint64_t h) { return w > 0 && h > 0 && w * h <= IMAGE_PIXELS_MAX; }

/* PNG and WebP give pixels that are not premultiplied. */
static void premultiply(Image *img) {
    size_t n = (size_t)img->width * img->height;
    for (size_t i = 0; i < n; i++) {
        uint32_t p = img->px[i], a = p >> 24;
        if (a == 255) continue;
        uint32_t r = (p >> 16 & 255) * a / 255, g = (p >> 8 & 255) * a / 255, b = (p & 255) * a / 255;
        img->px[i] = a << 24 | r << 16 | g << 8 | b;
    }
}

static bool decode_png(const uint8_t *data, size_t size, Image *img) {
    png_image im;
    memset(&im, 0, sizeof im);
    im.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&im, data, size)) return false;
    if (!size_ok(im.width, im.height)) { png_image_free(&im); return false; }
    im.format = PNG_FORMAT_BGRA;   /* the bytes B, G, R, A: a little-endian 0xAARRGGBB */
    img->px = malloc((size_t)im.width * im.height * 4);
    if (!img->px || !png_image_finish_read(&im, NULL, img->px, 0, NULL)) {
        free(img->px);
        img->px = NULL;
        png_image_free(&im);
        return false;
    }
    img->width = im.width;
    img->height = im.height;
    png_image_free(&im);
    premultiply(img);
    return true;
}

struct jpeg_fail { struct jpeg_error_mgr mgr; jmp_buf back; };

static void jpeg_quiet(j_common_ptr c) { (void)c; }   /* a damaged file is not a message on the terminal */

static void jpeg_fail(j_common_ptr c) { longjmp(((struct jpeg_fail *)c->err)->back, 1); }

static bool decode_jpeg(const uint8_t *data, size_t size, Image *img, int side) {
    struct jpeg_decompress_struct cinfo;
    struct jpeg_fail fail;
    cinfo.err = jpeg_std_error(&fail.mgr);
    fail.mgr.error_exit = jpeg_fail;
    fail.mgr.output_message = jpeg_quiet;
    if (setjmp(fail.back)) {
        jpeg_destroy_decompress(&cinfo);
        free(img->px);
        img->px = NULL;
        return false;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, data, size);
    jpeg_read_header(&cinfo, TRUE);
    if (!size_ok(cinfo.image_width, cinfo.image_height)) longjmp(fail.back, 1);
    cinfo.scale_num = 1;   /* for a preview, the decoder itself makes it 1/2, 1/4 or 1/8 as large: far faster than all of it */
    cinfo.scale_denom = 1;
    while (side > 0 && cinfo.scale_denom < 8 && cinfo.image_width / (cinfo.scale_denom * 2) >= (JDIMENSION)side &&
           cinfo.image_height / (cinfo.scale_denom * 2) >= (JDIMENSION)side)
        cinfo.scale_denom *= 2;
    cinfo.out_color_space = JCS_EXT_BGRX;   /* the bytes B, G, R, 255: a little-endian 0xFFRRGGBB */
    jpeg_calc_output_dimensions(&cinfo);
    img->px = malloc((size_t)cinfo.output_width * cinfo.output_height * 4);
    if (!img->px) longjmp(fail.back, 1);
    jpeg_start_decompress(&cinfo);
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = (JSAMPROW)(img->px + (size_t)cinfo.output_scanline * cinfo.output_width);
        jpeg_read_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_decompress(&cinfo);
    img->width = cinfo.output_width;
    img->height = cinfo.output_height;
    jpeg_destroy_decompress(&cinfo);
    return true;
}

static bool decode_webp(const uint8_t *data, size_t size, Image *img) {
    int w, h;
    if (!WebPGetInfo(data, size, &w, &h) || !size_ok((uint64_t)w, (uint64_t)h)) return false;
    img->px = malloc((size_t)w * (size_t)h * 4);
    if (!img->px || !WebPDecodeBGRAInto(data, size, (uint8_t *)img->px, (size_t)w * (size_t)h * 4, w * 4)) {
        free(img->px);
        img->px = NULL;
        return false;
    }
    img->width = (uint32_t)w;
    img->height = (uint32_t)h;
    premultiply(img);
    return true;
}

static bool decode_any(const uint8_t *d, size_t n, Image *img, int side) {
    memset(img, 0, sizeof *img);
    if (n >= 8 && memcmp(d, "\x89PNG\r\n\x1a\n", 8) == 0) return decode_png(d, n, img);
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return decode_jpeg(d, n, img, side);
    if (n >= 12 && memcmp(d, "RIFF", 4) == 0 && memcmp(d + 8, "WEBP", 4) == 0) return decode_webp(d, n, img);
    return false;
}

bool image_decode(const uint8_t *d, size_t n, Image *img) { return decode_any(d, n, img, 0); }

/* Averages the picture down until neither side is over `side`. */
static void shrink(Image *img, int side) {
    uint32_t w = img->width, h = img->height;
    if (side <= 0 || (w <= (uint32_t)side && h <= (uint32_t)side)) return;
    uint32_t nw = w >= h ? (uint32_t)side : (uint32_t)((uint64_t)w * side / h), nh = w >= h ? (uint32_t)((uint64_t)h * side / w) : (uint32_t)side;
    if (!nw) nw = 1;
    if (!nh) nh = 1;
    uint32_t *out = malloc((size_t)nw * nh * 4);
    if (!out) return;
    for (uint32_t y = 0; y < nh; y++) {
        uint32_t y0 = (uint32_t)((uint64_t)y * h / nh), y1 = (uint32_t)((uint64_t)(y + 1) * h / nh);
        if (y1 <= y0) y1 = y0 + 1;
        for (uint32_t x = 0; x < nw; x++) {
            uint32_t x0 = (uint32_t)((uint64_t)x * w / nw), x1 = (uint32_t)((uint64_t)(x + 1) * w / nw);
            if (x1 <= x0) x1 = x0 + 1;
            uint64_t sum[4] = { 0, 0, 0, 0 }, n = 0;
            for (uint32_t yy = y0; yy < y1; yy++)
                for (uint32_t xx = x0; xx < x1; xx++, n++) {
                    uint32_t p = img->px[(size_t)yy * w + xx];
                    for (int c = 0; c < 4; c++) sum[c] += p >> (8 * c) & 255;
                }
            out[(size_t)y * nw + x] = (uint32_t)(sum[3] / n) << 24 | (uint32_t)(sum[2] / n) << 16 | (uint32_t)(sum[1] / n) << 8 | (uint32_t)(sum[0] / n);
        }
    }
    free(img->px);
    img->px = out;
    img->width = nw;
    img->height = nh;
}

static bool load_file(const char *path, Image *img, int side) {
    memset(img, 0, sizeof *img);
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);   /* O_NONBLOCK: a pipe in the place of a file does not stop us */
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > IMAGE_FILE_MAX) {
        close(fd);
        return false;
    }
    size_t size = (size_t)st.st_size, got = 0;
    uint8_t *buf = malloc(size);
    while (buf && got < size) {
        ssize_t r = read(fd, buf + got, size - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    bool ok = buf && got == size && decode_any(buf, size, img, side);
    free(buf);
    if (ok) shrink(img, side);
    return ok;
}

bool image_load(const char *path, Image *img) { return load_file(path, img, 0); }
bool image_load_thumb(const char *path, int side, Image *img) { return side > 0 && load_file(path, img, side); }

void image_free(Image *img) {
    free(img->px);
    memset(img, 0, sizeof *img);
}

bool image_has_alpha(const Image *img) {
    size_t n = (size_t)img->width * img->height;
    for (size_t i = 0; img->px && i < n; i++)
        if (img->px[i] >> 24 != 255) return true;
    return false;
}

bool image_edge_average(const Image *img, uint32_t *rgb) {
    if (!img->px || !img->width || !img->height) return false;
    uint32_t w = img->width, h = img->height;
    uint64_t sum[3] = { 0, 0, 0 }, count = 0;
    for (uint32_t y = 0; y < h; y++) {
        /* the first and the last row: every pixel; the others: the first and the last */
        uint32_t step = (y == 0 || y == h - 1) ? 1 : (w > 1 ? w - 1 : 1);
        for (uint32_t x = 0; x < w; x += step) {
            uint32_t p = img->px[(size_t)y * w + x];
            if (p >> 24 != 255) continue;
            for (int c = 0; c < 3; c++) sum[c] += p >> (16 - 8 * c) & 255;
            count++;
        }
    }
    if (!count) return false;
    *rgb = (uint32_t)(sum[0] / count) << 16 | (uint32_t)(sum[1] / count) << 8 | (uint32_t)(sum[2] / count);
    return true;
}
