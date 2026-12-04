#ifndef RENDER_H
#define RENDER_H

#include "image.h"
#include "paper.h"
#include <stdint.h>

/* Draws the wallpaper into dst, width x height pixels of 0x00RRGGBB, `stride` bytes a row: the color `bg`, and over it
 * the picture (NULL: only the color). PAPER_FILL scales the picture until it covers everything and cuts what is over,
 * keeping its shape; PAPER_CENTER puts it in the middle at its own size (cut if it is larger). False if it could not. */
bool render_paper(uint32_t *dst, int width, int height, int stride, const Image *img, PaperMode mode, uint32_t bg);

#endif
