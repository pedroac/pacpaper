#define _GNU_SOURCE
#include "gui_kit.h"
#include "gui_win.h"
#include "atomic_file.h"
#include "config_file.h"
#include "field.h"
#include "haven.h"
#include "i18n.h"
#include "image.h"
#include "cmdjob.h"
#include "language.h"
#include "paper.h"
#include "paths.h"
#include "setting.h"
#include <dirent.h>
#include <errno.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

/* The window that chooses the wallpaper, for people who have never done it: what is on the screen now, then one of three
 * ways to change it (a color, one of your own pictures, or a picture found online), and whether it fills the screen. It
 * changes pacpaper.conf (only the lines it owns); pacpaper sees the change and draws. The network is curl's: the search
 * and the pictures are fetched by running it (job.h), never by this program. */

#ifndef WIN_MARGIN
#define WIN_MARGIN 8   /* the gap to the screen edge of an anchored window; this one is centered */
#endif
const char *const app_name = "pacpaperconf";

#define DESIGN_W 760
#define DESIGN_H 640
#define COLUMNS 4

typedef enum { LV_IDLE, LV_OK, LV_WARN, LV_ERROR } Level;
enum { H_NONE, H_CLOSE, H_TARGET, H_QUERY, H_SEARCH, H_SWATCH, H_RESULT, H_RESET, H_SOURCE, H_PRESET, H_ENTRY, H_UP, H_PICK };
enum { SRC_COLOR, SRC_FILE, SRC_ONLINE, SRC_COUNT };

/* Colors to start from, for a plain background. */
static const char *const PRESETS[] = { "1e1e2e", "11111b", "1a1b26", "0f172a", "282c34", "2e3440", "4c566a", "5e81ac", "2d4a3e", "3d2c4a", "4a2c2c",
                                       "000000", "808080", "d8dee9", "fdf6e3", "ffffff", "ff6b6b", "feca57", "1dd1a1", "54a0ff", "a29bfe", "fd79a8" };
#define NPRESET ((int)(sizeof PRESETS / sizeof PRESETS[0]))
/* The colors wallhaven can be asked for (it knows a fixed set of them). */
static const char *const SWATCHES[] = { "660000", "cc0000", "ff6600", "ffcc33", "cccc33", "77cc33", "669900", "66cccc", "0099cc", "0066cc",
                                        "333399", "663399", "ea4c88", "996633", "000000", "999999", "cccccc", "ffffff" };
#define NSWATCH ((int)(sizeof SWATCHES / sizeof SWATCHES[0]))

typedef struct {
    char name[256];
    bool dir, tried;
    Image thumb;
    cairo_surface_t *surface;
} Entry;

typedef struct {
    Kit k;
    int nmon;
    char mon[PAPER_MAX_OUTPUTS][PAPER_NAME_MAX + 1];
    int mon_w[PAPER_MAX_OUTPUTS], mon_h[PAPER_MAX_OUTPUTS];   /* 0 when pacpaper has not said */
    bool spawned;                                               /* we started it */
    int target;               /* 0: every monitor, n: monitor n - 1 */
    int source;               /* SRC_*: only its controls are shown */
    PaperMode mode;
    PaperConfig conf;         /* what the files say now */

    /* what is on the screen now */
    bool cur_color, cur_set;
    uint32_t cur_rgb, cur_bg;
    Image cur;
    cairo_surface_t *cur_surface;

    /* "My pictures" */
    char home[PAPER_PATH_MAX + 1], dir[PAPER_PATH_MAX + 1];
    Entry ent[PAPER_BROWSE_MAX];
    int nent, want;           /* want: a picture in view that has no small copy yet (-1: none) */
    bool cut;                 /* the folder has more than is listed */

    /* "Online pictures" */
    Field query;
    int swatch;               /* -1: any color */
    HavenResult res[HAVEN_RESULTS_MAX];
    int nres;
    Image thumb[HAVEN_RESULTS_MAX];
    cairo_surface_t *thumb_surface[HAVEN_RESULTS_MAX];
    Job search, thumbs, download, pick;   /* pick: the color picker */
    int picking;              /* the result being downloaded, -1 for none */
    /* the monitor that the download and the color picker were started for ("": all): another may be chosen meanwhile */
    char download_screen[PAPER_NAME_MAX + 1], pick_screen[PAPER_NAME_MAX + 1];

    char msg[200];
    int level;
    double view_top, view_bottom;
} Conf;

static volatile sig_atomic_t quit_requested;
static void on_signal(int sig) { (void)sig; quit_requested = 1; }

/* ---- messages ---- */

static void say(Conf *c, Level level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void say(Conf *c, Level level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->msg, sizeof c->msg, fmt, ap);
    va_end(ap);
    c->level = level;
    kit_message_shown(&c->k, c->msg, &c->level, level == LV_OK);
    c->k.dirty = true;
}

/* ---- where things are ---- */

static bool make_dirs(char *path) {   /* mkdir -p, private */
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        int r = mkdir(path, 0700);
        *p = '/';
        if (r != 0 && errno != EEXIST) return false;
    }
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

/* pacpaper's folder in the person's cache or data folder (paths_cache, paths_data_home): made if it is not there. */
static bool app_dir(bool (*where)(char *, size_t), char *out, size_t size) {
    char base[PATHS_LEN];
    if (!where(base, sizeof base)) return false;
    int n = snprintf(out, size, "%s/pacpaper", base);
    return n > 0 && (size_t)n < size && make_dirs(out);
}

static bool user_conf_path(char *out, size_t size) { return pac_config_path(NULL, "pacpaper", 1, out, size); }

/* ---- monitors and settings ---- */

static void load_conf(Conf *c) {
    paper_config_init(&c->conf);
    for (int which = 0; which < PAC_CONFIG_LOCATIONS; which++) {
        char path[PAC_FILE_PATH_MAX];
        if (pac_config_path(NULL, "pacpaper", which, path, sizeof path)) pac_config_load_file("pacpaper", path, paper_config_handler, &c->conf);
    }
}

/* The names come from the compositor; the sizes from pacpaper, which writes them where we can read (see pacpaper.c). */
static void load_monitors(Conf *c) {
    char chosen[PAPER_NAME_MAX + 1] = "";
    if (c->target > 0) snprintf(chosen, sizeof chosen, "%s", c->mon[c->target - 1]);
    c->target = 0;
    c->nmon = win_output_count(c->k.win);
    if (c->nmon > PAPER_MAX_OUTPUTS) c->nmon = PAPER_MAX_OUTPUTS;
    for (int i = 0; i < c->nmon; i++) {
        snprintf(c->mon[i], sizeof c->mon[i], "%s", win_output_name(c->k.win, i));
        c->mon_w[i] = c->mon_h[i] = 0;
        if (c->nmon > 1 && strcmp(c->mon[i], chosen) == 0) c->target = i + 1;   /* the same monitor, wherever it is now */
    }
    const char *dir = getenv("XDG_RUNTIME_DIR");
    char path[PAC_FILE_PATH_MAX], line[PAPER_NAME_MAX + 32];
    if (!dir || snprintf(path, sizeof path, "%s/pacpaper-outputs", dir) >= (int)sizeof path) return;
    FILE *f = fopen(path, "re");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *sp = strrchr(line, ' ');
        int w, h;
        if (!sp || sscanf(sp + 1, "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0) continue;
        *sp = '\0';
        for (int i = 0; i < c->nmon; i++)
            if (strcmp(c->mon[i], line) == 0) { c->mon_w[i] = w; c->mon_h[i] = h; }
    }
    fclose(f);
}

/* Whether the compositor's monitors are no longer the ones listed. */
static bool monitors_changed(const Conf *c) {
    int n = win_output_count(c->k.win);
    if (n > PAPER_MAX_OUTPUTS) n = PAPER_MAX_OUTPUTS;
    if (n != c->nmon) return true;
    for (int i = 0; i < n; i++)
        if (strncmp(c->mon[i], win_output_name(c->k.win, i), PAPER_NAME_MAX) != 0) return true;
    return false;
}

/* The wallpaper program is started for the person: they should not have to know there is one. */
static void ensure_wallpaper_program(Conf *c) {
    if (c->spawned || paper_running()) return;
    c->spawned = true;
    char *argv[] = { "pacpaper", NULL };
    job_spawn_detached(argv);
}

/* A wallpaper was set: if the pacpaper service is running, restart it; otherwise enable it (and start it) for the person.
 * Without the service installed, the program is started by hand if it is not running. The text is fixed: nothing from
 * outside goes into it. */
static void apply_service(Conf *c) {
    c->spawned = true;
    char *argv[] = { "sh", "-c",
        "if systemctl --user is-active --quiet pacpaper.service; then systemctl --user restart pacpaper.service; "
        "else systemctl --user enable --now pacpaper.service || pacpaper; fi", NULL };
    job_spawn_detached(argv);
}

static const char *target_name(const Conf *c) { return c->target > 0 ? c->mon[c->target - 1] : NULL; }

/* The size to ask for: the monitor's, or for every monitor the first one that pacpaper has told us about. */
static void target_size(const Conf *c, int *w, int *h) {
    *w = *h = 0;
    for (int i = c->target > 0 ? c->target - 1 : 0; i < c->nmon; i++) {
        if (c->mon_w[i]) { *w = c->mon_w[i]; *h = c->mon_h[i]; return; }
        if (c->target > 0) return;
    }
}

/* screen: a monitor's name, or NULL for all of them. */
static bool write_setting(Conf *c, const char *screen, const char *base, const char *value) {
    char path[PAC_FILE_PATH_MAX];
    if (!user_conf_path(path, sizeof path)) return false;
    char *slash = strrchr(path, '/');
    *slash = '\0';
    bool dir = make_dirs(path);
    *slash = '/';
    load_conf(c);
    return dir && paper_conf_write(path, &c->conf, screen, base, value, c->mon, c->nmon);
}

/* What is on the screen now: a small copy of it, to show. */
static void show_target(Conf *c) {
    load_conf(c);
    PaperSetting s;
    paper_config_for(&c->conf, target_name(c), &s);
    c->mode = s.mode;
    c->cur_bg = s.color;
    if (c->cur_surface) cairo_surface_destroy(c->cur_surface);
    c->cur_surface = NULL;
    image_free(&c->cur);
    c->cur_set = s.wallpaper[0] != '\0';
    c->cur_color = paper_color_parse(s.wallpaper, &c->cur_rgb);
    char path[PAPER_PATH_MAX + 1];
    if (c->cur_set && !c->cur_color && paper_path_expand(s.wallpaper, path, sizeof path) && image_load_thumb(path, 420, &c->cur))
        c->cur_surface = cairo_image_surface_create_for_data((unsigned char *)c->cur.px, CAIRO_FORMAT_ARGB32, (int)c->cur.width, (int)c->cur.height, (int)c->cur.width * 4);
    c->k.dirty = true;
}

/* ---- applying ---- */

static void hex(uint32_t rgb, char *out) { snprintf(out, 8, "%06x", rgb & 0xffffff); }

static void finish_apply(Conf *c, bool ok, const char *what) {
    load_monitors(c);
    show_target(c);
    if (!ok) { say(c, LV_ERROR, "%s", _("Sorry, the wallpaper could not be saved.")); return; }
    apply_service(c);
    say(c, LV_OK, "%s", what);
}

/* One of the person's own pictures: how it is shown is decided for them (paper_choose_mode). A picture that is put in the
 * middle gets the average of the colors along its edges behind it. */
static void use_picture(Conf *c, const char *path) {
    if (!paper_value_ok(path)) { say(c, LV_WARN, "%s", _("Sorry, this picture cannot be used while its name or folder has a space followed by #.")); return; }
    Image img;
    if (!image_load(path, &img)) { say(c, LV_WARN, "%s", _("Sorry, that picture cannot be opened.")); return; }
    int sw, sh;
    target_size(c, &sw, &sh);
    c->mode = paper_choose_mode(img.width, img.height, image_has_alpha(&img), (unsigned)sw, (unsigned)sh);
    uint32_t edge = 0;
    bool centered = c->mode == PAPER_CENTER, suggest = centered && image_edge_average(&img, &edge);
    image_free(&img);
    const char *screen = target_name(c);
    bool ok = write_setting(c, screen, "wallpaper", path) && write_setting(c, screen, "mode", centered ? "center" : "fill");
    if (ok && suggest) {
        char value[8];
        hex(edge, value);
        ok = write_setting(c, screen, "color", value);
    }
    finish_apply(c, ok, centered ? _("This picture is small, so it is in the middle on a matching background.") : _("Done! This is your wallpaper now."));
}

/* A picture from the internet that has been saved: its first color goes behind it. */
static void use_downloaded(Conf *c, int i, const char *path) {
    const char *screen = c->download_screen[0] ? c->download_screen : NULL;
    c->mode = PAPER_FILL;   /* they are asked for in the size of the screen */
    bool ok = write_setting(c, screen, "wallpaper", path) && write_setting(c, screen, "mode", "fill");
    if (ok && c->res[i].ncolors > 0) {
        char value[8];
        hex(c->res[i].colors[0], value);
        ok = write_setting(c, screen, "color", value);
    }
    finish_apply(c, ok, _("Done! This is your wallpaper now."));
}

/* ---- the color picker ---- */

/* An external program (pacolor by default) that prints the chosen color, or nothing. Its command is split at spaces
 * and run without a shell. */
static void start_pick(Conf *c) {
    if (job_running(&c->pick)) return;
    const char *cmd = pac_setting("color_picker");
    char line[256], *argv[PAPER_PICKER_ARGS + 1];
    snprintf(line, sizeof line, "%s", cmd && *cmd ? cmd : "pacolor");
    int n = 0;
    for (char *save, *w = strtok_r(line, " \t", &save); w && n < PAPER_PICKER_ARGS; w = strtok_r(NULL, " \t", &save)) argv[n++] = w;
    argv[n] = NULL;
    if (n == 0 || !job_start(&c->pick, argv, NULL, false, PAPER_PICKER_SECONDS * 1000LL)) {
        say(c, LV_ERROR, "%s", _("Sorry, the color picker could not be started. Is it installed?"));
        return;
    }
    snprintf(c->pick_screen, sizeof c->pick_screen, "%s", c->target > 0 ? target_name(c) : "");
    say(c, LV_IDLE, "%s", _("Choose a color in the other window."));
}

static void pick_done(Conf *c, bool ok) {
    uint32_t rgb;
    if (!ok || !c->pick.buf || !paper_picker_parse(c->pick.buf, &rgb)) {   /* cancelled, or nothing usable */
        say(c, LV_IDLE, "%s", _("No color was chosen."));
        return;
    }
    char value[8];
    hex(rgb, value);
    finish_apply(c, write_setting(c, c->pick_screen[0] ? c->pick_screen : NULL, "wallpaper", value), _("Done! This is your wallpaper now."));
}

/* A monitor goes back to what is set for every monitor. */
static void reset_target(Conf *c) {
    const char *screen = target_name(c);
    if (!screen) return;
    char name[PAPER_NAME_MAX + 1];
    snprintf(name, sizeof name, "%s", screen);
    bool ok = write_setting(c, name, "wallpaper", NULL) && write_setting(c, name, "mode", NULL) && write_setting(c, name, "color", NULL);
    finish_apply(c, ok, _("This screen now has the same wallpaper as the others."));
}

/* ---- my pictures ---- */

static bool picture_name(const char *name) {
    const char *dot = strrchr(name, '.');
    return dot && (strcasecmp(dot, ".png") == 0 || strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0 || strcasecmp(dot, ".webp") == 0);
}

static void free_entries(Conf *c) {
    for (int i = 0; i < c->nent; i++) {
        if (c->ent[i].surface) cairo_surface_destroy(c->ent[i].surface);
        image_free(&c->ent[i].thumb);
    }
    c->nent = 0;
}

/* The pictures and folders of a folder: if there are too many, the first ones, folders first. */
static void browse_open(Conf *c, const char *dir) {
    static PaperName list[PAPER_BROWSE_MAX];
    int count = 0;
    free_entries(c);
    snprintf(c->dir, sizeof c->dir, "%s", dir);
    c->want = -1;
    c->cut = false;
    c->k.sc.scroll = 0;
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof list[0].name) continue;
        char path[PAPER_PATH_MAX + 300];
        struct stat st;
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path || stat(path, &st) != 0) continue;
        bool isdir = S_ISDIR(st.st_mode);
        if (!isdir && !(S_ISREG(st.st_mode) && picture_name(e->d_name))) continue;
        count = paper_list_add(list, count, PAPER_BROWSE_MAX, e->d_name, isdir, &c->cut);
    }
    if (d) closedir(d);
    for (; c->nent < count; c->nent++) {
        Entry *n = &c->ent[c->nent];
        memset(n, 0, sizeof *n);
        memcpy(n->name, list[c->nent].name, sizeof n->name);
        n->dir = list[c->nent].dir;
    }
    c->k.dirty = true;
}

static void browse_start(Conf *c) {
    const char *home = getenv("HOME");
    if (!home || home[0] != '/' || strlen(home) > PAPER_PATH_MAX - 20) home = "/";
    snprintf(c->home, sizeof c->home, "%s", home);
    char pictures[PAPER_PATH_MAX + 1];
    struct stat st;
    snprintf(pictures, sizeof pictures, "%s/Pictures", home);
    browse_open(c, stat(pictures, &st) == 0 && S_ISDIR(st.st_mode) ? pictures : home);
}

static bool browse_can_go_up(const Conf *c) { return strcmp(c->dir, c->home) != 0 && strcmp(c->dir, "/") != 0; }

static void browse_up(Conf *c) {
    char up[PAPER_PATH_MAX + 1];
    snprintf(up, sizeof up, "%s", c->dir);
    char *slash = strrchr(up, '/');
    if (!slash) return;
    if (slash == up) up[1] = '\0';
    else *slash = '\0';
    browse_open(c, up);
}

/* One small copy at a time, for the pictures in view, so that the window stays alive while they come. */
static void browse_load_one(Conf *c) {
    int i = c->want;
    c->want = -1;
    if (i < 0 || i >= c->nent) return;
    Entry *e = &c->ent[i];
    char path[PAPER_PATH_MAX + 300];
    e->tried = true;
    if (snprintf(path, sizeof path, "%s/%s", c->dir, e->name) >= (int)sizeof path) return;
    if (image_load_thumb(path, PAPER_THUMB_SIDE, &e->thumb))
        e->surface = cairo_image_surface_create_for_data((unsigned char *)e->thumb.px, CAIRO_FORMAT_ARGB32, (int)e->thumb.width, (int)e->thumb.height, (int)e->thumb.width * 4);
    c->k.dirty = true;
}

/* ---- online pictures (curl) ---- */

static const char *const CURL_COMMON[] = { "curl", "-sS", "-g", "-f", "-L", "--max-redirs", "3", "--proto", "=https", "--proto-redir", "=https" };
#define NCOMMON ((int)(sizeof CURL_COMMON / sizeof CURL_COMMON[0]))

static void free_thumbs(Conf *c) {
    for (int i = 0; i < HAVEN_RESULTS_MAX; i++) {
        if (c->thumb_surface[i]) cairo_surface_destroy(c->thumb_surface[i]);
        c->thumb_surface[i] = NULL;
        image_free(&c->thumb[i]);
    }
}

/* Thumbnails arrive as "ID.part": once curl has ended by itself (it removes what failed) they are whole and get their
 * name; after a curl that was stopped, they are thrown away. */
static void settle_thumbs(Conf *c, const char *dir, bool keep) {
    for (int i = 0; i < c->nres; i++) {
        char done[PAC_FILE_PATH_MAX], part[PAC_FILE_PATH_MAX];
        if (snprintf(done, sizeof done, "%s/%s", dir, c->res[i].id) >= (int)sizeof done ||
            snprintf(part, sizeof part, "%s/%s.part", dir, c->res[i].id) >= (int)sizeof part) continue;
        if (!keep || rename(part, done) != 0) unlink(part);
    }
}

static void stop_thumbs(Conf *c) {
    char dir[PAC_FILE_PATH_MAX];
    if (!job_running(&c->thumbs)) return;
    job_kill(&c->thumbs);
    if (app_dir(paths_cache, dir, sizeof dir)) settle_thumbs(c, dir, false);
}

static void start_search(Conf *c) {
    if (job_running(&c->download)) return;
    stop_thumbs(c);
    job_kill(&c->search);
    load_monitors(c);
    int w, h;
    char url[1024];
    target_size(c, &w, &h);
    if (!haven_search_url(c->query.text, w, h, c->swatch >= 0 ? SWATCHES[c->swatch] : NULL, url, sizeof url)) { say(c, LV_WARN, "%s", _("That is too long to search for.")); return; }
    char timeout[12];
    snprintf(timeout, sizeof timeout, "%d", HAVEN_SEARCH_SECONDS);
    char *argv[NCOMMON + 5];
    int n = 0;
    for (int i = 0; i < NCOMMON; i++) argv[n++] = (char *)CURL_COMMON[i];
    argv[n++] = "--max-time"; argv[n++] = timeout; argv[n++] = url; argv[n] = NULL;
    free_thumbs(c);
    c->nres = 0;
    if (!job_start(&c->search, argv, NULL, true, (HAVEN_SEARCH_SECONDS + 5) * 1000LL)) { say(c, LV_ERROR, "%s", _("Sorry, searching needs the program curl, and it is not installed.")); return; }
    say(c, LV_IDLE, "%s", _("Searching…"));
}

static void load_thumbs(Conf *c, const char *dir) {
    for (int i = 0; i < c->nres; i++) {
        char path[PAC_FILE_PATH_MAX];
        if (snprintf(path, sizeof path, "%s/%s", dir, c->res[i].id) >= (int)sizeof path) continue;
        if (!image_load_thumb(path, PAPER_THUMB_SIDE, &c->thumb[i])) continue;
        c->thumb_surface[i] = cairo_image_surface_create_for_data((unsigned char *)c->thumb[i].px, CAIRO_FORMAT_ARGB32,
                                                                  (int)c->thumb[i].width, (int)c->thumb[i].height, (int)c->thumb[i].width * 4);
    }
    c->k.dirty = true;
}

static void start_thumbs(Conf *c) {
    char dir[PAC_FILE_PATH_MAX];
    if (c->nres == 0 || !app_dir(paths_cache, dir, sizeof dir)) return;
    char timeout[12], *argv[NCOMMON + 9 + 2 * HAVEN_RESULTS_MAX * 2];
    static char paths[HAVEN_RESULTS_MAX][PAC_FILE_PATH_MAX];
    snprintf(timeout, sizeof timeout, "%d", HAVEN_SEARCH_SECONDS * 3);
    int n = 0, need = 0;
    for (int i = 0; i < NCOMMON; i++) argv[n++] = (char *)CURL_COMMON[i];
    argv[n++] = "--remove-on-error"; argv[n++] = "--parallel"; argv[n++] = "--max-time"; argv[n++] = timeout; argv[n++] = "--max-filesize"; argv[n++] = "4194304";
    for (int i = 0; i < c->nres; i++) {
        if (snprintf(paths[i], sizeof paths[i], "%s/%s", dir, c->res[i].id) >= (int)sizeof paths[i]) continue;
        if (access(paths[i], R_OK) == 0) continue;   /* seen before */
        size_t len = strlen(paths[i]);
        if (len + sizeof ".part" > sizeof paths[i]) continue;
        memcpy(paths[i] + len, ".part", sizeof ".part");
        unlink(paths[i]);   /* a left-over of a crash must not pass for a new one */
        argv[n++] = "-o"; argv[n++] = paths[i]; argv[n++] = c->res[i].thumb;
        need++;
    }
    argv[n] = NULL;
    if (need == 0) { load_thumbs(c, dir); return; }
    job_start(&c->thumbs, argv, NULL, false, HAVEN_SEARCH_SECONDS * 3000LL + 5000);
}

static void start_download(Conf *c, int i) {
    if (job_running(&c->download) || i < 0 || i >= c->nres) return;
    char dir[PAC_FILE_PATH_MAX], part[PAC_FILE_PATH_MAX], timeout[12], size[16];
    if (!app_dir(paths_data_home, dir, sizeof dir) ||
        snprintf(part, sizeof part, "%s/wallhaven-%s.%s.part", dir, c->res[i].id, c->res[i].ext) >= (int)sizeof part) { say(c, LV_ERROR, "%s", _("Sorry, there is no place to keep the picture.")); return; }
    snprintf(timeout, sizeof timeout, "%d", HAVEN_DOWNLOAD_SECONDS);
    snprintf(size, sizeof size, "%d", IMAGE_FILE_MAX);
    char *argv[NCOMMON + 9];
    int n = 0;
    for (int k = 0; k < NCOMMON; k++) argv[n++] = (char *)CURL_COMMON[k];
    argv[n++] = "--max-time"; argv[n++] = timeout; argv[n++] = "--max-filesize"; argv[n++] = size;
    argv[n++] = "-o"; argv[n++] = part; argv[n++] = c->res[i].path; argv[n] = NULL;
    if (!job_start(&c->download, argv, NULL, false, (HAVEN_DOWNLOAD_SECONDS + 5) * 1000LL)) { say(c, LV_ERROR, "%s", _("Sorry, getting pictures needs the program curl, and it is not installed.")); return; }
    c->picking = i;
    snprintf(c->download_screen, sizeof c->download_screen, "%s", c->target > 0 ? target_name(c) : "");
    say(c, LV_IDLE, "%s", _("Getting your picture…"));
}

static void download_done(Conf *c, bool ok) {
    int i = c->picking;
    c->picking = -1;
    char dir[PAC_FILE_PATH_MAX], part[PAC_FILE_PATH_MAX], done[PAC_FILE_PATH_MAX];
    if (i < 0 || !app_dir(paths_data_home, dir, sizeof dir)) return;
    if (snprintf(part, sizeof part, "%s/wallhaven-%s.%s.part", dir, c->res[i].id, c->res[i].ext) >= (int)sizeof part ||
        snprintf(done, sizeof done, "%s/wallhaven-%s.%s", dir, c->res[i].id, c->res[i].ext) >= (int)sizeof done) return;
    Image img;
    if (ok && image_load(part, &img)) {   /* what was sent is a picture we can draw, or it is not kept */
        image_free(&img);
        if (rename(part, done) == 0) { use_downloaded(c, i, done); return; }
    }
    unlink(part);
    say(c, LV_ERROR, "%s", _("Sorry, that picture could not be downloaded. Please try again."));
}

static void search_done(Conf *c, bool ok) {
    if (!ok) {   /* what went wrong is for whoever started this from a terminal, not for the person */
        fprintf(stderr, "%s: search failed: %.200s\n", app_name, c->search.buf ? c->search.buf : "");
        say(c, LV_ERROR, "%s", _("Sorry, no pictures could be found. Is the computer connected to the internet?"));
        return;
    }
    c->nres = haven_parse(c->search.buf, c->res, HAVEN_RESULTS_MAX);
    if (c->nres == 0) { say(c, LV_WARN, "%s", _("Nothing found. Try other words, or another color.")); return; }
    say(c, LV_IDLE, "%s", _("Click a picture to use it."));
    start_thumbs(c);
}

/* ---- input ---- */

static void activate(Conf *c, int kind, int index) {
    switch (kind) {
    case H_CLOSE: win_close(c->k.win); break;
    case H_TARGET: c->target = index; show_target(c); break;
    case H_QUERY: break;
    case H_SEARCH: start_search(c); break;
    case H_SWATCH: c->swatch = c->swatch == index ? -1 : index; break;
    case H_RESULT: start_download(c, index); break;
    case H_RESET: reset_target(c); break;
    case H_SOURCE:
        c->source = index; c->k.sc.scroll = 0;
        if (index == SRC_ONLINE && c->nres == 0 && !job_running(&c->search)) start_search(c);
        break;
    case H_UP: browse_up(c); break;
    case H_PICK: start_pick(c); break;
    case H_ENTRY:
        if (index < 0 || index >= c->nent) break;
        if (c->ent[index].dir) {
            char path[PAPER_PATH_MAX + 300];
            if (snprintf(path, sizeof path, "%s/%s", c->dir, c->ent[index].name) < (int)sizeof c->dir) browse_open(c, path);
        } else {
            char path[PAPER_PATH_MAX + 300];
            if (snprintf(path, sizeof path, "%s/%s", c->dir, c->ent[index].name) < (int)sizeof path) use_picture(c, path);
        }
        break;
    case H_PRESET: {
        char value[8];
        hex((uint32_t)strtoul(PRESETS[index], NULL, 16), value);
        finish_apply(c, write_setting(c, target_name(c), "wallpaper", value), _("Done! This is your wallpaper now."));
        break;
    }
    default: break;
    }
    c->k.dirty = true;
}

static void key(void *data, uint32_t sym, const char *text, unsigned held) {
    Conf *c = data;
    Kit *k = &c->k;
    k->kbd = true;
    k->dirty = true;
    bool typing = c->source == SRC_ONLINE && (k->focus_kind == H_QUERY || kit_focus_position(k) < 0);
    switch (sym) {
    case XKB_KEY_Escape: win_close(k->win); return;
    case XKB_KEY_Tab: kit_move_focus(k, 1); return;
    case XKB_KEY_ISO_Left_Tab: kit_move_focus(k, -1); return;
    case XKB_KEY_Down: if (typing) kit_move_focus(k, 1); else k->sc.scroll += 40 * k->ts; return;
    case XKB_KEY_Up: if (typing) kit_move_focus(k, -1); else k->sc.scroll -= 40 * k->ts; return;
    case XKB_KEY_Page_Down: k->sc.scroll += k->sc.view_h * 0.8; return;
    case XKB_KEY_Page_Up: k->sc.scroll -= k->sc.view_h * 0.8; return;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter:
        if (typing) start_search(c);
        else if (kit_focus_position(k) >= 0) activate(c, k->focus_kind, k->focus_index);
        return;
    case XKB_KEY_space:
        if (!typing && kit_focus_position(k) >= 0) { activate(c, k->focus_kind, k->focus_index); return; }
        break;
    default: break;
    }
    if (!typing) return;
    if (kit_is_paste_key(sym, held)) {
        if (kit_paste_field(k, &c->query, 0, false) == KIT_PASTE_TOO_LONG) say(c, LV_WARN, "%s", _("That is too long."));
        return;
    }
    FieldKeyEvent e = { .keysym = sym, .text = text, .held = held };
    field_edit_key(&c->query, &e, HAVEN_QUERY_MAX);
}

static void pointer(void *data, double x, double y, int button) {
    Conf *c = data;
    Kit *k = &c->k;
    if (kit_scrollbar_pointer(k, x, y, button)) return;
    int i = kit_hit_at(k, x, y);
    int kind = i >= 0 ? k->hits[i].kind : H_NONE, index = i >= 0 ? k->hits[i].index : 0;
    if (button == 0) {
        if (kind != k->hover_kind || index != k->hover_index || k->kbd) {
            k->hover_kind = kind;
            k->hover_index = index;
            k->kbd = false;
            k->dirty = true;
            win_set_cursor(k->win, kind == H_NONE ? WIN_CURSOR_DEFAULT : kind == H_QUERY ? WIN_CURSOR_TEXT : WIN_CURSOR_POINTER);
        }
        return;
    }
    k->kbd = false;
    if (button == 1 && i >= 0) activate(c, kind, index);
    k->dirty = true;
}

static void scrolled(void *data, double dy) {
    Conf *c = data;
    c->k.sc.scroll += dy;
    c->k.dirty = true;
}

static void redraw(void *data) { ((Conf *)data)->k.dirty = true; }

static double scale_for(void *data, double known, double guess, double screen_short) {
    return kit_scale_for(&((Conf *)data)->k, DESIGN_H, known, guess, screen_short);
}

static const WinHandlers HANDLERS = { .key = key, .pointer = pointer, .scroll = scrolled, .redraw = redraw, .scale = scale_for };

/* ---- drawing ---- */

static void rgb_source(cairo_t *cr, uint32_t rgb) { cairo_set_source_rgb(cr, (rgb >> 16 & 255) / 255.0, (rgb >> 8 & 255) / 255.0, (rgb & 255) / 255.0); }

static void chip(Conf *c, cairo_t *cr, double x, double y, const char *text, bool on, int kind, int index) {
    Kit *k = &c->k;
    double w = kit_label_width(k, cr, text, true, 15) + 28 * k->ts;
    kit_button(k, cr, x, y, w, 36 * k->ts, text, on, true, kind, index, true, c->view_top, c->view_bottom);
}

static double chip_width(Conf *c, cairo_t *cr, const char *text) { return kit_label_width(&c->k, cr, text, true, 15) + 28 * c->k.ts + 8 * c->k.ts; }

static void draw_field(Conf *c, cairo_t *cr, Field *f, double x, double y, double w, const char *hint) {
    Kit *k = &c->k;
    double s = k->ts, h = 40 * s;
    kit_color(cr, k->c.bg, 1);
    kit_round_rect(cr, x, y, w, h, 10 * s);
    cairo_fill(cr);
    kit_color(cr, k->c.accent, 1);
    cairo_set_line_width(cr, 2 * s);
    kit_round_rect(cr, x + s, y + s, w - 2 * s, h - 2 * s, 9 * s);
    cairo_stroke(cr);
    kit_add_hit(k, x, y, w, h, H_QUERY, 0, true, c->view_top, c->view_bottom);
    double tx = x + 14 * s, cy = y + h / 2, tw = 0;
    if (f->len == 0) kit_label(k, cr, tx, cy, w - 28 * s, hint, false, 15, k->c.dim);
    else tw = kit_label(k, cr, tx, cy, w - 28 * s, f->text, false, 15.5, k->c.text);
    kit_color(cr, k->c.text, 1);
    cairo_rectangle(cr, tx + tw + 1.5 * s, cy - 10 * s, 1.5 * s, 20 * s);
    cairo_fill(cr);
    if (kit_is_focus(k, H_QUERY, 0)) kit_focus_ring(k, cr, x - 2 * s, y - 2 * s, w + 4 * s, h + 4 * s, 11 * s);
}

/* A picture, as large as needed to cover the rectangle, from its middle. */
static void cover(cairo_t *cr, cairo_surface_t *img, double x, double y, double w, double h) {
    double iw = cairo_image_surface_get_width(img), ih = cairo_image_surface_get_height(img), sc = fmax(w / iw, h / ih);
    cairo_translate(cr, x + (w - iw * sc) / 2, y + (h - ih * sc) / 2);
    cairo_scale(cr, sc, sc);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_paint(cr);
}

/* The wallpaper now, as it is on the screen. */
static void draw_preview(Conf *c, cairo_t *cr, double x, double y, double w, double h) {
    Kit *k = &c->k;
    double s = k->ts;
    cairo_save(cr);
    kit_round_rect(cr, x, y, w, h, 10 * s);
    cairo_clip(cr);
    if (c->cur_color) {
        rgb_source(cr, c->cur_rgb);
        cairo_paint(cr);
    } else if (c->cur_surface) {
        rgb_source(cr, c->cur_bg);
        cairo_paint(cr);
        if (c->mode == PAPER_CENTER) {   /* whole, in the middle, with the color around it */
            double iw = cairo_image_surface_get_width(c->cur_surface), ih = cairo_image_surface_get_height(c->cur_surface), sc = fmin(w / iw, h / ih) * 0.7;
            cairo_translate(cr, x + (w - iw * sc) / 2, y + (h - ih * sc) / 2);
            cairo_scale(cr, sc, sc);
            cairo_set_source_surface(cr, c->cur_surface, 0, 0);
            cairo_paint(cr);
        } else {
            cover(cr, c->cur_surface, x, y, w, h);
        }
    } else {
        kit_color(cr, k->c.bg, 1);
        cairo_paint(cr);
    }
    cairo_restore(cr);
    kit_color(cr, k->c.rule, 1);
    cairo_set_line_width(cr, s);
    kit_round_rect(cr, x + 0.5, y + 0.5, w - 1, h - 1, 10 * s);
    cairo_stroke(cr);
    if (!c->cur_color && !c->cur_surface) kit_label(k, cr, x + 14 * s, y + h / 2, w - 28 * s, c->cur_set ? _("Cannot be shown") : _("Nothing yet"), false, 14, k->c.dim);
}

/* A tile of a grid: a picture (or its place while it comes), or a folder. */
static void draw_tile(Conf *c, cairo_t *cr, cairo_surface_t *img, const char *folder, int kind, int index, double x, double y, double w, double h, uint32_t strip, bool has_strip) {
    Kit *k = &c->k;
    double s = k->ts;
    cairo_save(cr);
    kit_round_rect(cr, x, y, w, h, 8 * s);
    cairo_clip(cr);
    kit_color(cr, k->c.card, 1);
    cairo_paint(cr);
    if (img) cover(cr, img, x, y, w, h);
    cairo_restore(cr);
    if (folder) {   /* a folder: its shape, and its name */
        double fx = x + w / 2 - 22 * s, fy = y + h / 2 - 24 * s;
        kit_color(cr, k->c.accent, 0.9);
        kit_round_rect(cr, fx, fy, 20 * s, 10 * s, 3 * s);
        cairo_fill(cr);
        kit_round_rect(cr, fx, fy + 5 * s, 44 * s, 30 * s, 5 * s);
        cairo_fill(cr);
        kit_label(k, cr, x + 8 * s, y + h - 14 * s, w - 16 * s, folder, true, 13, k->c.text);
    }
    if (has_strip) {   /* the color that goes behind it when it is chosen */
        rgb_source(cr, strip);
        cairo_rectangle(cr, x + 8 * s, y + h - 14 * s, 22 * s, 6 * s);
        cairo_fill(cr);
    }
    if (kit_is_hover(k, kind, index) || (kind == H_RESULT && c->picking == index)) {
        kit_color(cr, k->c.accent, 1);
        cairo_set_line_width(cr, 3 * s);
        kit_round_rect(cr, x + 1.5 * s, y + 1.5 * s, w - 3 * s, h - 3 * s, 7 * s);
        cairo_stroke(cr);
    }
    kit_add_hit(k, x, y, w, h, kind, index, true, c->view_top, c->view_bottom);
    if (kit_is_focus(k, kind, index)) kit_focus_ring(k, cr, x - 2 * s, y - 2 * s, w + 4 * s, h + 4 * s, 10 * s);
}

static void draw(Conf *c) {
    Kit *k = &c->k;
    if (!k->dirty || !win_ready(k->win)) return;
    k->dirty = false;
    cairo_t *cr = win_begin(k->win);
    if (!cr) return;
    double s = k->ts, W = win_width(k->win), H = win_height(k->win), pad = kit_pad(k), cw = W - 2 * pad;
    k->nhits = 0;
    double y = kit_frame(k, cr, _("Wallpaper"), H_CLOSE);
    c->view_top = y + 4 * s;
    c->view_bottom = H - 6 * s;
    k->sc.view_h = c->view_bottom - c->view_top;
    kit_clamp_scroll(k);
    cairo_save(cr);
    cairo_rectangle(cr, 0, c->view_top, W, c->view_bottom - c->view_top);
    cairo_clip(cr);
    y = c->view_top - k->sc.scroll;
    double y0 = y, bw = 100 * s, pr = 14 * s;   /* the width of a button beside a field, and the padding of a card */
    c->want = c->want >= 0 && c->want < c->nent && !c->ent[c->want].tried ? c->want : -1;

    /* Which screen, if there are several. */
    if (c->nmon > 1) {
        kit_label(k, cr, pad, y + 12 * s, cw, _("Which screen?"), true, 14, k->c.dim);
        y += 28 * s;
        double x = pad;
        const char *all = _("All screens");
        chip(c, cr, x, y, all, c->target == 0, H_TARGET, 0);
        x += chip_width(c, cr, all);
        for (int i = 0; i < c->nmon; i++) {
            char label[24];
            snprintf(label, sizeof label, _("Screen %d"), i + 1);
            double w = chip_width(c, cr, label);
            if (x + w > pad + cw) { x = pad; y += 44 * s; }
            chip(c, cr, x, y, label, c->target == i + 1, H_TARGET, i + 1);
            x += w;
        }
        y += 52 * s;
    }

    /* What is on the screen now. */
    double pw = 224 * s, ph = 126 * s;
    draw_preview(c, cr, pad, y, pw, ph);
    double tx = pad + pw + 20 * s, tw = cw - pw - 20 * s;
    kit_label(k, cr, tx, y + 22 * s, tw, _("Your wallpaper now"), true, 18, k->c.text);
    const char *what = !c->cur_set ? _("Nothing yet. Choose one below!") : c->cur_color ? _("A plain color") : c->mode == PAPER_CENTER ? _("A picture, in the middle") : _("A picture, filling the screen");
    kit_label(k, cr, tx, y + 52 * s, tw, what, false, 15, k->c.dim);
    if (c->target > 0 && c->cur_set) {
        const char *same = _("Same as the other screens");
        double rw = kit_label_width(k, cr, same, true, 15) + 28 * s;
        kit_button(k, cr, tx, y + 76 * s, rw, 36 * s, same, false, true, H_RESET, 0, true, c->view_top, c->view_bottom);
    }
    y += ph + 22 * s;

    /* One way to choose at a time. */
    {
        const char *names[SRC_COUNT] = { _("Colors"), _("My pictures"), _("Pictures online") };
        double th = 46 * s, sw = cw / SRC_COUNT;
        kit_color(cr, k->c.card, 1);
        kit_round_rect(cr, pad, y, cw, th, 12 * s);
        cairo_fill(cr);
        for (int i = 0; i < SRC_COUNT; i++) {
            bool on = c->source == i, hov = kit_is_hover(k, H_SOURCE, i);
            if (on || hov) {
                kit_color(cr, on ? k->c.accent : k->c.hover, 1);
                kit_round_rect(cr, pad + i * sw + 4 * s, y + 4 * s, sw - 8 * s, th - 8 * s, 9 * s);
                cairo_fill(cr);
            }
            double lw = kit_label_width(k, cr, names[i], true, 16);
            kit_label(k, cr, pad + i * sw + (sw - lw) / 2, y + th / 2, sw - 8 * s, names[i], true, 16, on ? k->c.bg : k->c.text);
            kit_add_hit(k, pad + i * sw, y, sw, th, H_SOURCE, i, true, c->view_top, c->view_bottom);
            if (kit_is_focus(k, H_SOURCE, i)) kit_focus_ring(k, cr, pad + i * sw + 2 * s, y + 2 * s, sw - 4 * s, th - 4 * s, 11 * s);
        }
        y += th + 14 * s;
    }

    /* The card of the way: its height is known before it is drawn. */
    const double lab = 30 * s;
    int cols = (int)((cw - 2 * pr + 10 * s) / (44 * s));
    if (cols < 1) cols = 1;
    int prows = (NPRESET + cols - 1) / cols;
    double card_h = pr + pr;
    if (c->source == SRC_COLOR) card_h += lab + prows * 44 * s - 6 * s + 50 * s;
    else if (c->source == SRC_FILE) card_h += lab - 8 * s;
    else card_h += lab + 54 * s + lab + 40 * s - 8 * s;
    kit_color(cr, k->c.card, 0.55);
    kit_round_rect(cr, pad, y, cw, card_h, 14 * s);
    cairo_fill(cr);
    double cx = pad + pr, cwid = cw - 2 * pr, cy = y + pr;

    if (c->source == SRC_COLOR) {
        kit_label(k, cr, cx, cy + 12 * s, cwid, _("Click a color"), true, 15, k->c.text);
        cy += lab;
        for (int i = 0; i < NPRESET; i++) {
            double px = cx + (i % cols) * 44 * s, py = cy + (i / cols) * 44 * s, d = 34 * s;
            uint32_t rgb = (uint32_t)strtoul(PRESETS[i], NULL, 16);
            rgb_source(cr, rgb);
            kit_round_rect(cr, px, py, d, d, 9 * s);
            cairo_fill(cr);
            bool cur = c->cur_color && c->cur_rgb == rgb;
            kit_color(cr, cur ? k->c.accent : k->c.rule, 1);
            cairo_set_line_width(cr, cur ? 3 * s : s);
            kit_round_rect(cr, px + 0.5 * s, py + 0.5 * s, d - s, d - s, 9 * s);
            cairo_stroke(cr);
            if (kit_is_hover(k, H_PRESET, i)) {
                kit_color(cr, k->c.text, 1);
                cairo_set_line_width(cr, 2.5 * s);
                kit_round_rect(cr, px - 2 * s, py - 2 * s, d + 4 * s, d + 4 * s, 11 * s);
                cairo_stroke(cr);
            }
            kit_add_hit(k, px, py, d, d, H_PRESET, i, true, c->view_top, c->view_bottom);
            if (kit_is_focus(k, H_PRESET, i)) kit_focus_ring(k, cr, px - 3 * s, py - 3 * s, d + 6 * s, d + 6 * s, 11 * s);
        }
        kit_button(k, cr, cx, cy + prows * 44 * s + 4 * s, 200 * s, 40 * s, job_running(&c->pick) ? _("Choosing…") : _("Pick another color…"),
                   false, !job_running(&c->pick), H_PICK, 0, true, c->view_top, c->view_bottom);
    } else if (c->source == SRC_FILE) {
        kit_label(k, cr, cx, cy + 12 * s, cwid, _("Click a picture from your computer"), true, 15, k->c.text);
        cy += lab;
    } else {
        kit_label(k, cr, cx, cy + 12 * s, cwid, _("What would you like to see?"), true, 15, k->c.text);
        cy += lab;
        bool busy = job_running(&c->search);
        draw_field(c, cr, &c->query, cx, cy, cwid - bw - 10 * s - 20 * s, _("mountains, space, cats…"));
        kit_button(k, cr, cx + cwid - bw - 20 * s, cy, bw + 20 * s, 40 * s, busy ? _("Searching…") : _("Search"), true, !busy, H_SEARCH, 0, true, c->view_top, c->view_bottom);
        cy += 54 * s;
        kit_label(k, cr, cx, cy + 10 * s, cwid, _("A color you like (you can skip this)"), false, 13.5, k->c.dim);
        cy += lab - 6 * s;
        double sx = cx, sw = 26 * s;
        for (int i = 0; i < NSWATCH; i++) {   /* click again for any color */
            rgb_source(cr, (uint32_t)strtoul(SWATCHES[i], NULL, 16));
            kit_round_rect(cr, sx, cy, sw, sw, 6 * s);
            cairo_fill(cr);
            if (c->swatch == i || kit_is_hover(k, H_SWATCH, i)) {
                kit_color(cr, c->swatch == i ? k->c.accent : k->c.text, 1);
                cairo_set_line_width(cr, 3 * s);
                kit_round_rect(cr, sx - 2 * s, cy - 2 * s, sw + 4 * s, sw + 4 * s, 8 * s);
                cairo_stroke(cr);
            }
            kit_add_hit(k, sx, cy, sw, sw, H_SWATCH, i, true, c->view_top, c->view_bottom);
            if (kit_is_focus(k, H_SWATCH, i)) kit_focus_ring(k, cr, sx - 3 * s, cy - 3 * s, sw + 6 * s, sw + 6 * s, 9 * s);
            sx += sw + 9 * s;
        }
        cy += 40 * s;
    }
    y += card_h + 12 * s;

    if (c->msg[0]) {
        PacColor col = c->level == LV_ERROR ? k->c.error : c->level == LV_WARN ? k->c.warn : c->level == LV_OK ? k->c.ok : k->c.dim;
        kit_label(k, cr, pad, y + 10 * s, cw, c->msg, true, 15, col);
        y += 34 * s;
    }

    /* The pictures to choose from. */
    double gap = 10 * s, cell = (cw - (COLUMNS - 1) * gap) / COLUMNS, th = cell * 9 / 16;
    if (c->source == SRC_ONLINE && c->nres > 0) {
        for (int i = 0; i < c->nres; i++)
            draw_tile(c, cr, c->thumb_surface[i], NULL, H_RESULT, i, pad + (i % COLUMNS) * (cell + gap), y + (i / COLUMNS) * (th + gap), cell, th,
                      c->res[i].ncolors ? c->res[i].colors[0] : 0, c->res[i].ncolors > 0);
        y += ((c->nres + COLUMNS - 1) / COLUMNS) * (th + gap);
    } else if (c->source == SRC_FILE) {
        const char *where = strrchr(c->dir, '/');
        where = where && where[1] ? where + 1 : c->dir;
        int slot = 0;
        kit_label(k, cr, pad, y + 12 * s, cw - 130 * s, where, true, 14, k->c.dim);
        if (browse_can_go_up(c)) kit_button(k, cr, pad + cw - 120 * s, y - 2 * s, 120 * s, 32 * s, _("Go back"), false, true, H_UP, 0, true, c->view_top, c->view_bottom);
        y += 36 * s;
        for (int i = 0; i < c->nent; i++, slot++) {
            double tx0 = pad + (slot % COLUMNS) * (cell + gap), ty = y + (slot / COLUMNS) * (th + gap);
            Entry *e = &c->ent[i];
            if (!e->dir && !e->tried && c->want < 0 && ty + th > c->view_top && ty < c->view_bottom) c->want = i;   /* in view: its small copy is next */
            draw_tile(c, cr, e->surface, e->dir ? e->name : NULL, H_ENTRY, i, tx0, ty, cell, th, 0, false);
        }
        y += ((slot + COLUMNS - 1) / COLUMNS) * (th + gap);
        if (c->nent == 0) {
            kit_label(k, cr, pad, y + 12 * s, cw, _("There are no pictures in this folder."), false, 14, k->c.dim);
            y += 34 * s;
        }
        if (c->cut) {
            char note[160];
            snprintf(note, sizeof note, _("Not everything in this folder fits: only the first %d are shown."), PAPER_BROWSE_MAX);
            kit_label(k, cr, pad, y + 12 * s, cw, note, false, 14, k->c.dim);
            y += 34 * s;
        }
    }
    y += 12 * s;
    cairo_restore(cr);
    kit_end_scroll(k, cr, W, c->view_top, y - y0);
    win_end(k->win, cr);
}

/* ---- main ---- */

static bool on_config(const char *key, const char *value, void *data) {
    (void)data;
    if (strcmp(key, "contrast") == 0 && strcmp(value, "normal") != 0 && strcmp(value, "high") != 0) return false;
    return pac_setting_set(key, value);
}

static void check_job(Conf *c, Job *j, void (*done)(Conf *, bool)) {
    bool ok = false;
    if (j->fd >= 0 && job_read(j, &ok) == 1) {
        if (done) done(c, ok);
        job_reset(j);
    }
}

static void thumbs_done(Conf *c, bool ok) {
    char dir[PAC_FILE_PATH_MAX];
    (void)ok;   /* some may be there even so */
    if (!app_dir(paths_cache, dir, sizeof dir)) return;
    settle_thumbs(c, dir, true);
    load_thumbs(c, dir);
}

/* A job past its time limit is stopped, and has failed. */
static void expire_job(Conf *c, Job *j, void (*done)(Conf *, bool)) {
    if (!job_running(j) || !j->deadline || job_now_ms() < j->deadline) return;
    if (j->cap > 0) j->buf[j->len] = '\0';
    if (j == &c->thumbs) stop_thumbs(c);
    else job_kill(j);
    done(c, false);
    job_reset(j);
}

int main(void) {
    setlocale(LC_ALL, "");
#ifndef NO_I18N
    bindtextdomain("pacpaper", LOCALEDIR);
    bind_textdomain_codeset("pacpaper", "UTF-8");
    textdomain("pacpaper");
#endif
    pac_config_load(app_name, on_config, NULL);
    const char *language = pac_setting("language");
    if (language && *language) pac_set_language(language);

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigset_t blocked, waiting;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGINT);
    sigaddset(&blocked, SIGTERM);
    sigprocmask(SIG_BLOCK, &blocked, &waiting);

    const char *contrast = pac_setting("contrast"), *scale_text = pac_setting("text_scale");
    UiOptions uo = { .high_contrast = contrast && strcmp(contrast, "high") == 0, .text_scale = 1, .font = pac_setting("font"), .language = pac_setting("language") };
    if (scale_text) pac_text_scale_parse(scale_text, &uo.text_scale);

    static Conf conf;
    Conf *c = &conf;
    c->swatch = -1;
    c->picking = -1;
    c->want = -1;
    job_init(&c->search, HAVEN_JSON_MAX);
    job_init(&c->thumbs, 1);
    job_init(&c->download, 1);
    job_init(&c->pick, PAPER_PICKER_OUT_MAX + 1);
    if (!kit_init(&c->k, &uo)) { fprintf(stderr, "%s: could not load a font\n", app_name); return 1; }
    Win *win = win_create(DESIGN_W, DESIGN_H, ANCHOR_CENTER, WIN_MARGIN, true, &HANDLERS, c);
    if (!win) { fprintf(stderr, "%s: could not open the window (needs a Wayland compositor)\n", app_name); return 1; }
    c->k.win = win;
    load_monitors(c);
    ensure_wallpaper_program(c);
    show_target(c);
    browse_start(c);
    c->source = !c->cur_set ? SRC_COLOR : c->cur_color ? SRC_COLOR : SRC_FILE;

    while (win_running(win) && !quit_requested) {
        draw(c);
        if (!win_prepare(win)) break;
        struct pollfd fds[5] = { { .fd = win_fd(win), .events = POLLIN }, { .fd = c->search.fd, .events = POLLIN },
                                 { .fd = c->thumbs.fd, .events = POLLIN }, { .fd = c->download.fd, .events = POLLIN }, { .fd = c->pick.fd, .events = POLLIN } };
        int wait = kit_speech_timeout(&c->k), rep = win_repeat_timeout(win);
        long long now = job_now_ms();
        Job *jobs[4] = { &c->search, &c->thumbs, &c->download, &c->pick };
        for (int i = 0; i < 4; i++)   /* a job that does not answer is ended at its time limit (expire_job): wake up for it */
            if (jobs[i]->fd >= 0 && jobs[i]->deadline) {
                long long left = jobs[i]->deadline - now;
                if (left < 0) left = 0;
                if (wait < 0 || left < wait) wait = (int)left;
            }
        if (rep >= 0 && (wait < 0 || rep < wait)) wait = rep;
        if (c->want >= 0) wait = 0;   /* a small copy to make: no waiting, but events first */
        struct timespec ts = { .tv_sec = wait / 1000, .tv_nsec = (wait % 1000) * 1000000L };
        ppoll(fds, 5, wait >= 0 ? &ts : NULL, &waiting);
        if (!win_read(win, fds[0].revents & POLLIN) || (fds[0].revents & (POLLERR | POLLHUP))) break;
        win_repeat(win);
        kit_speech_tick(&c->k);
        check_job(c, &c->search, search_done);
        check_job(c, &c->thumbs, thumbs_done);
        check_job(c, &c->download, download_done);
        check_job(c, &c->pick, pick_done);
        expire_job(c, &c->search, search_done);
        expire_job(c, &c->thumbs, thumbs_done);
        expire_job(c, &c->download, download_done);
        expire_job(c, &c->pick, pick_done);
        if (monitors_changed(c)) { load_monitors(c); show_target(c); }
        if (c->want >= 0 && !(fds[0].revents & POLLIN)) browse_load_one(c);
    }
    job_kill(&c->search);
    stop_thumbs(c);
    job_kill(&c->download);
    job_kill(&c->pick);
    free_thumbs(c);
    free_entries(c);
    if (c->cur_surface) cairo_surface_destroy(c->cur_surface);
    image_free(&c->cur);
    job_free(&c->search);
    job_free(&c->thumbs);
    job_free(&c->download);
    job_free(&c->pick);
    win_destroy(win);
    kit_destroy(&c->k);
    return 0;
}
