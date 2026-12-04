#ifndef PAPER_TUNABLES_H
#define PAPER_TUNABLES_H

/* Sizes and limits of pacpaper and pacpaperconf. Each can be set when building:
 *     make CFLAGS="-O2 -DIMAGE_PIXELS_MAX=33554432" */

/* The monitors that can have a setting of their own. */
#ifndef PAPER_MAX_OUTPUTS
#define PAPER_MAX_OUTPUTS 8
#endif
/* The longest name of a monitor ("DP-1"), and the longest path of a wallpaper, in bytes. */
#ifndef PAPER_NAME_MAX
#define PAPER_NAME_MAX 63
#endif
#ifndef PAPER_PATH_MAX
#define PAPER_PATH_MAX 1023
#endif
/* The largest settings file that the configuration window rewrites, in bytes. */
#ifndef PAPER_CONF_MAX
#define PAPER_CONF_MAX 65536
#endif

/* The largest image file that is read, in bytes, and the most pixels one may have (a pixel is 4 bytes in memory:
 * 64 Mpx is 256 MiB, more than an 8K picture). A bigger one is refused, not shrunk. */
#ifndef IMAGE_FILE_MAX
#define IMAGE_FILE_MAX (64 << 20)
#endif
#ifndef IMAGE_PIXELS_MAX
#define IMAGE_PIXELS_MAX (64u << 20)
#endif
/* A picture from a person's own folder that is smaller than the screen is still filled if it is at least this much of the
 * screen in each direction, and its shape (width / height) is within this much of the screen's, in percent. */
#ifndef PAPER_LARGE_PERCENT
#define PAPER_LARGE_PERCENT 60
#endif
#ifndef PAPER_RATIO_PERCENT
#define PAPER_RATIO_PERCENT 10
#endif
/* The configuration window: pictures that one search shows, the most the answer may take, how long curl may take
 * (seconds) and the most a downloaded wallpaper may be (bytes). */
#ifndef HAVEN_RESULTS_MAX
#define HAVEN_RESULTS_MAX 24
#endif
#ifndef HAVEN_JSON_MAX
#define HAVEN_JSON_MAX (1 << 20)
#endif
#ifndef HAVEN_SEARCH_SECONDS
#define HAVEN_SEARCH_SECONDS 20
#endif
#ifndef HAVEN_DOWNLOAD_SECONDS
#define HAVEN_DOWNLOAD_SECONDS 120
#endif
#ifndef HAVEN_COLORS_MAX
#define HAVEN_COLORS_MAX 8
#endif
#ifndef HAVEN_EXCLUDE
#define HAVEN_EXCLUDE "-smoking -sexy -scary"
#endif
#ifndef HAVEN_QUERY_MAX
#define HAVEN_QUERY_MAX 120
#endif

/* The color picker (a program, "color_picker" in pacpaperconf.conf): the longest output taken as a color, the words
 * of its command line, and how long it may stay open (seconds: a person is choosing). */
#ifndef PAPER_PICKER_OUT_MAX
#define PAPER_PICKER_OUT_MAX 32
#endif
#ifndef PAPER_PICKER_ARGS
#define PAPER_PICKER_ARGS 8
#endif
#ifndef PAPER_PICKER_SECONDS
#define PAPER_PICKER_SECONDS 600
#endif

/* The picture chooser of pacpaperconf: the most pictures and folders it lists in a folder, and the longest side of the
 * small copies it shows (and keeps in memory: 150 of 220 pixels are about 14 MB). */
#ifndef PAPER_BROWSE_MAX
#define PAPER_BROWSE_MAX 150
#endif
#ifndef PAPER_THUMB_SIDE
#define PAPER_THUMB_SIDE 220
#endif

#endif
