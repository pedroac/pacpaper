#ifndef PAPER_H
#define PAPER_H

#include "paper_tunables.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What pacpaper.conf says. The file is "key = value" lines (pacommon's config_file.h):
 *     wallpaper = #1e1e2e  or  /path/to/image     what to show: a color or an image
 *     mode      = fill | center                    how an image is placed
 *     color     = #rrggbb                          what is around an image that does not fill the screen
 * and the same three with a monitor's name after a dot (wallpaper.DP-1) for that monitor only. */

typedef enum { PAPER_FILL, PAPER_CENTER } PaperMode;

typedef struct {
    char wallpaper[PAPER_PATH_MAX + 1];   /* "" when not set */
    PaperMode mode;
    uint32_t color;                       /* 0xRRGGBB */
    bool has_mode, has_color;
} PaperSetting;

typedef struct {
    PaperSetting global;
    struct { char name[PAPER_NAME_MAX + 1]; PaperSetting s; } out[PAPER_MAX_OUTPUTS];
    int count;
} PaperConfig;

/* The defaults: no wallpaper, fill, black. */
void paper_config_init(PaperConfig *c);
/* A PacConfigHandler; data is a PaperConfig. */
bool paper_config_handler(const char *key, const char *value, void *data);
/* What applies to a monitor: its own settings over the global ones. */
void paper_config_for(const PaperConfig *c, const char *output, PaperSetting *out);

/* How a picture of iw x ih pixels is best shown on a screen of sw x sh (0: not known), when a person chose it from
 * their own pictures: fill if it is as large as the screen; else centered if it has transparency; else fill if it is
 * large (at least PAPER_LARGE_PERCENT of the screen in each direction) and its shape is close to the screen's (within
 * PAPER_RATIO_PERCENT); else, too small, centered. */
PaperMode paper_choose_mode(unsigned iw, unsigned ih, bool has_alpha, unsigned sw, unsigned sh);

/* "#rrggbb", "rrggbb" or "#rgb"; false for anything else. */
bool paper_color_parse(const char *text, uint32_t *rgb);
/* What a color picker prints: "#rrggbb", "#rrggbbaa" (the alpha is dropped) or "#rgb", with white space around.
 * False for nothing or anything else. */
bool paper_picker_parse(const char *text, uint32_t *rgb);
/* The wallpaper as a path: "~/" is the home folder. False if it does not fit. */
bool paper_path_expand(const char *value, char *out, size_t size);
/* One wallpaper program for each Wayland display, held by a lock in $XDG_RUNTIME_DIR. paper_lock takes it for as long
 * as this process lives: false only if another process has it. paper_running asks, without taking it. */
bool paper_lock(void);
bool paper_running(void);

/* A name in a folder, and the list of the first `max` of them: folders first, then by name. */
typedef struct { char name[256]; bool dir; } PaperName;
/* Puts a name where it belongs in list (n names, room for max): the new n. *cut is set if a name had to be left out. */
int paper_list_add(PaperName *list, int n, int max, const char *name, bool dir, bool *cut);

/* Sets base ("wallpaper", "mode", "color"; value NULL: removes it) for the monitor `screen`, or for every monitor
 * (NULL): then the monitors in `connected` that conf gives their own base lose it, so that the new value shows. */
bool paper_conf_write(const char *path, const PaperConfig *conf, const char *screen, const char *base, const char *value,
                      char connected[][PAPER_NAME_MAX + 1], int nconnected);

/* Whether a value can be written to the settings file and read back: no newline, and no "#" that would start a comment
 * (at its start, or after a space or tab). */
bool paper_value_ok(const char *value);

/* The value of key in the settings file at path set to value (NULL: the line is removed): the line is replaced where it
 * is, or added at the end, and nothing else in the file changes (its comments stay). A file that is not there is made.
 * A symbolic link is followed (what it points to is rewritten) and a file keeps its mode.
 * False, with the file untouched, if the file cannot be read, is too large, key has a newline or "=", or the value is
 * not paper_value_ok. */
bool paper_conf_set(const char *path, const char *key, const char *value);

#endif
