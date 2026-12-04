#ifndef IMAGE_H
#define IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A picture in memory: width x height pixels of 0xAARRGGBB, premultiplied (what Cairo and pixman call ARGB32). */
typedef struct {
    uint32_t width, height;
    uint32_t *px;
} Image;

/* Reads a PNG, JPEG or WebP file (told apart by what it starts with, not by its name). Refuses what is not a regular
 * file, is over IMAGE_FILE_MAX bytes or has more than IMAGE_PIXELS_MAX pixels (paper_tunables.h). */
bool image_load(const char *path, Image *img);
/* A small copy for showing in a list: neither side is over `side` (a JPEG is decoded at a fraction of its size, which is
 * much faster). The shape is kept. */
bool image_load_thumb(const char *path, int side, Image *img);
/* The same for a file that is already in memory. */
bool image_decode(const uint8_t *data, size_t size, Image *img);
void image_free(Image *img);

/* True if any pixel is not fully opaque. */
bool image_has_alpha(const Image *img);
/* The average color (0xRRGGBB) of the opaque pixels along the four edges: what is around the picture, if it is put in
 * the middle of a screen. False if there are none. */
bool image_edge_average(const Image *img, uint32_t *rgb);

#endif
