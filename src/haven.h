#ifndef HAVEN_H
#define HAVEN_H

#include "paper_tunables.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The wallhaven search the configuration window uses (https://wallhaven.cc/api/v1/search on wallhaven.cc): the address to ask for, and
 * what the answer, a JSON text, says. The network itself is curl's (haven only builds its arguments and reads its output). */

typedef struct {
    char id[16];          /* letters and digits: it names the file the wallpaper is saved as */
    char ext[5];          /* jpg or png, from the file type */
    char path[256];       /* where the full picture is (https) */
    char thumb[256];      /* where the small one is (https) */
    uint32_t colors[HAVEN_COLORS_MAX];   /* 0xRRGGBB, the most important first */
    int ncolors;
} HavenResult;

/* The search address for `query` (any text: it is escaped), pictures of exactly width x height (0: any size) and, if
 * color is not NULL, near that color (rrggbb, as wallhaven writes it). False if it does not fit. */
bool haven_search_url(const char *query, int width, int height, const char *color, char *out, size_t size);
/* The results in an answer, at most max; one that is not well formed or has an address that is not https is left out. */
int haven_parse(const char *json, HavenResult *out, int max);

#endif
