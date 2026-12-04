#define _GNU_SOURCE
#include "atomic_file.h"
#include "config_file.h"
#include "image.h"
#include "paper.h"
#include "render.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client.h>

/* The wallpaper: one surface in the background layer of each monitor, drawn once and then left alone. Nothing is kept
 * between draws but the settings and the monitors: the picture is read, drawn into a buffer for the compositor, and freed. */

#define MAX_OUTPUTS 16

typedef struct {
    struct wl_output *wl;
    uint32_t global;
    char name[PAPER_NAME_MAX + 1];
    int32_t mode_w, mode_h, scale, transform;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer;
    struct wp_viewport *viewport;
    int32_t width, height;    /* logical size, as the compositor said: 0 until then */
} Output;

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct wp_viewporter *viewporter;
static Output outputs[MAX_OUTPUTS];
static int noutputs;
static PaperConfig config;
static volatile sig_atomic_t quit, reload;

/* ---- the settings ---- */

static void load_config(void) {
    paper_config_init(&config);
    for (int which = 0; which < PAC_CONFIG_LOCATIONS; which++) {
        char path[PAC_FILE_PATH_MAX];
        if (pac_config_path(NULL, "pacpaper", which, path, sizeof path)) pac_config_load_file("pacpaper", path, paper_config_handler, &config);
    }
}

/* ---- the buffer ---- */

typedef struct { void *data; size_t size; struct wl_buffer *buffer; } Buf;

static void released(void *data, struct wl_buffer *buffer) {
    Buf *b = data;
    munmap(b->data, b->size);
    wl_buffer_destroy(buffer);
    free(b);
}
static const struct wl_buffer_listener buffer_listener = { .release = released };

/* A buffer of w x h pixels, its memory shared with the compositor; freed when the compositor lets go of it. */
static Buf *buffer_new(int w, int h) {
    size_t size = (size_t)w * (size_t)h * 4;
    int fd = memfd_create("pacpaper", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    Buf *b = calloc(1, sizeof *b);
    if (!b || ftruncate(fd, (off_t)size) != 0) { free(b); close(fd); return NULL; }
    b->data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (b->data == MAP_FAILED) { free(b); close(fd); return NULL; }
    b->size = size;
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    b->buffer = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(b->buffer, &buffer_listener, b);
    return b;
}

/* ---- drawing ---- */

/* Pixels of the monitor, turned if the monitor is. */
static void pixel_size(const Output *o, int *w, int *h) {
    bool turned = o->transform & 1;   /* 90, 270 and the flipped ones: WL_OUTPUT_TRANSFORM_90 is 1, _270 is 3, _FLIPPED_90 is 5, ... */
    *w = turned ? o->mode_h : o->mode_w;
    *h = turned ? o->mode_w : o->mode_h;
}

typedef struct { char path[PAPER_PATH_MAX + 1]; Image img; bool ok; bool has; } Loaded;   /* the last picture read, in one pass over the monitors */

static void draw(Output *o, Loaded *last) {
    if (!o->width || !o->height) return;
    int w, h;
    pixel_size(o, &w, &h);
    if (!viewporter || w <= 0 || h <= 0) { w = o->width * o->scale; h = o->height * o->scale; }   /* no viewporter: whole scales only */
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return;

    PaperSetting s;
    paper_config_for(&config, o->name, &s);
    uint32_t bg = s.color;
    const Image *img = NULL;
    if (s.wallpaper[0] && !paper_color_parse(s.wallpaper, &bg)) {
        char path[PAPER_PATH_MAX + 1];
        if (paper_path_expand(s.wallpaper, path, sizeof path)) {
            if (!last->has || strcmp(last->path, path) != 0) {
                if (last->ok) image_free(&last->img);
                strcpy(last->path, path);
                last->has = true;
                last->ok = image_load(path, &last->img);
                if (!last->ok) fprintf(stderr, "pacpaper: cannot read the wallpaper %s (a PNG, JPEG or WebP file)\n", path);
            }
            if (last->ok) img = &last->img;
        }
    }
    Buf *b = buffer_new(w, h);
    if (!b) return;
    if (!render_paper(b->data, w, h, w * 4, img, s.mode, bg)) fprintf(stderr, "pacpaper: could not draw the wallpaper\n");
    if (viewporter) wp_viewport_set_destination(o->viewport, o->width, o->height);
    else wl_surface_set_buffer_scale(o->surface, o->scale);
    wl_surface_attach(o->surface, b->buffer, 0, 0);
    wl_surface_damage_buffer(o->surface, 0, 0, w, h);
    wl_surface_commit(o->surface);
}

static void draw_all(void) {
    Loaded last = { .has = false };
    for (int i = 0; i < noutputs; i++) draw(&outputs[i], &last);
    if (last.ok) image_free(&last.img);
}

/* What pacpaperconf needs to know to ask for pictures of the right size: "NAME WxH" for each monitor. */
static void write_outputs(void) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) return;
    char path[PAC_FILE_PATH_MAX], text[MAX_OUTPUTS * (PAPER_NAME_MAX + 24)];
    size_t n = 0;
    if (snprintf(path, sizeof path, "%s/pacpaper-outputs", dir) >= (int)sizeof path) return;
    for (int i = 0; i < noutputs; i++) {
        int w, h;
        pixel_size(&outputs[i], &w, &h);
        if (!outputs[i].name[0] || w <= 0 || h <= 0) continue;
        n += (size_t)snprintf(text + n, sizeof text - n, "%s %dx%d\n", outputs[i].name, w, h);
    }
    atomic_write(path, text, n);
}

/* ---- the monitors ---- */

static void draw_one(Output *o) {
    Loaded last = { .has = false };
    draw(o, &last);
    if (last.ok) image_free(&last.img);
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    Output *o = data;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    o->width = (int32_t)w;
    o->height = (int32_t)h;
    draw_one(o);
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *l) {
    (void)l;
    Output *o = data;
    o->width = o->height = 0;   /* the monitor went: its global is removed next */
}
static const struct zwlr_layer_surface_v1_listener layer_listener = { .configure = layer_configure, .closed = layer_closed };

static void surface_make(Output *o) {
    o->surface = wl_compositor_create_surface(compositor);
    struct wl_region *none = wl_compositor_create_region(compositor);   /* clicks go to what is behind */
    wl_surface_set_input_region(o->surface, none);
    wl_region_destroy(none);
    if (viewporter) o->viewport = wp_viewporter_get_viewport(viewporter, o->surface);
    o->layer = zwlr_layer_shell_v1_get_layer_surface(layer_shell, o->surface, o->wl, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "pacpaper");
    zwlr_layer_surface_v1_set_anchor(o->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(o->layer, 0, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(o->layer, -1);   /* under the bars, not moved by them */
    zwlr_layer_surface_v1_add_listener(o->layer, &layer_listener, o);
    wl_surface_commit(o->surface);
}

static void out_geometry(void *d, struct wl_output *w, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *mk, const char *md, int32_t transform) {
    (void)w; (void)x; (void)y; (void)pw; (void)ph; (void)sp; (void)mk; (void)md;
    ((Output *)d)->transform = transform;
}
static void out_mode(void *d, struct wl_output *w, uint32_t flags, int32_t width, int32_t height, int32_t refresh) {
    (void)w; (void)refresh;
    Output *o = d;
    if (flags & WL_OUTPUT_MODE_CURRENT) { o->mode_w = width; o->mode_h = height; }
}
static void out_done(void *d, struct wl_output *w) {
    (void)w;
    Output *o = d;
    if (!o->surface) surface_make(o);
    else draw_one(o);   /* its size or turn may have changed without its logical size */
    write_outputs();
}
static void out_scale(void *d, struct wl_output *w, int32_t f) { (void)w; ((Output *)d)->scale = f > 0 ? f : 1; }
static void out_name(void *d, struct wl_output *w, const char *name) {
    (void)w;
    snprintf(((Output *)d)->name, sizeof(((Output *)d)->name), "%s", name);
}
static void out_description(void *d, struct wl_output *w, const char *t) { (void)d; (void)w; (void)t; }
static const struct wl_output_listener output_listener = {
    .geometry = out_geometry, .mode = out_mode, .done = out_done, .scale = out_scale, .name = out_name, .description = out_description,
};

static void output_destroy(Output *o) {
    if (o->viewport) wp_viewport_destroy(o->viewport);
    if (o->layer) zwlr_layer_surface_v1_destroy(o->layer);
    if (o->surface) wl_surface_destroy(o->surface);
    if (wl_output_get_version(o->wl) >= WL_OUTPUT_RELEASE_SINCE_VERSION) wl_output_release(o->wl);
    else wl_output_destroy(o->wl);
}

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version) {
    (void)d;
    if (strcmp(iface, wl_compositor_interface.name) == 0) compositor = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (strcmp(iface, wl_shm_interface.name) == 0) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) layer_shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
    else if (strcmp(iface, wp_viewporter_interface.name) == 0) viewporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
    else if (strcmp(iface, wl_output_interface.name) == 0 && noutputs < MAX_OUTPUTS) {
        Output *o = &outputs[noutputs++];
        memset(o, 0, sizeof *o);
        o->scale = 1;
        o->global = name;
        o->wl = wl_registry_bind(r, name, &wl_output_interface, version < 4 ? version : 4);
        wl_output_add_listener(o->wl, &output_listener, o);
    }
}
static void global_remove(void *d, struct wl_registry *r, uint32_t name) {
    (void)d; (void)r;
    for (int i = 0; i < noutputs; i++) {
        if (outputs[i].global != name) continue;
        output_destroy(&outputs[i]);
        memmove(&outputs[i], &outputs[i + 1], (size_t)(noutputs - i - 1) * sizeof outputs[0]);
        noutputs--;
        /* the listeners were given the address of the slot: they follow the monitors that moved down */
        for (int k = i; k < noutputs; k++) {
            wl_output_set_user_data(outputs[k].wl, &outputs[k]);
            if (outputs[k].layer) zwlr_layer_surface_v1_set_user_data(outputs[k].layer, &outputs[k]);
        }
        write_outputs();
        return;
    }
}
static const struct wl_registry_listener registry_listener = { .global = global, .global_remove = global_remove };

/* ---- the loop ---- */

static void on_signal(int sig) {
    if (sig == SIGHUP) reload = 1;
    else quit = 1;
}

/* If the user's settings are a symbolic link, the folder of what it points to is watched too. */
static int own_watch = -1, link_watch = -1;
static char link_name[NAME_MAX + 1];

static void watch_link(int fd) {
    char path[PAC_FILE_PATH_MAX], real[PATH_MAX];
    struct stat st;
    link_watch = -1;
    if (!pac_config_path(NULL, "pacpaper", 1, path, sizeof path) || lstat(path, &st) != 0 || !S_ISLNK(st.st_mode) || !realpath(path, real)) return;
    char *slash = strrchr(real, '/');
    if (!slash || slash == real || snprintf(link_name, sizeof link_name, "%s", slash + 1) >= (int)sizeof link_name) return;
    *slash = '\0';
    link_watch = inotify_add_watch(fd, real, IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE);
}

/* A watch on the folder of the user's settings (the file is replaced, not written in place, so the folder is watched). */
static int watch_config(void) {
    int fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    char path[PAC_FILE_PATH_MAX];
    if (fd < 0 || !pac_config_path(NULL, "pacpaper", 1, path, sizeof path)) return fd;
    char *slash = strrchr(path, '/');
    if (slash) *slash = '\0';
    mkdir(path, 0700);   /* the window writes there; not the same folder as before if it was not there */
    own_watch = inotify_add_watch(fd, path, IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE);
    watch_link(fd);
    return fd;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        fprintf(stderr, "usage: pacpaper\nThe wallpaper, read from pacpaper.conf (see README.md); pacpaperconf changes it.\n");
        return strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0 ? 0 : 2;
    }
    if (!paper_lock()) {   /* a success: a service that finds one running must not be restarted for it */
        fprintf(stderr, "pacpaper: it is already running\n");
        return 0;
    }
    load_config();
    display = wl_display_connect(NULL);
    if (!display) { fprintf(stderr, "pacpaper: cannot connect to Wayland\n"); return 1; }
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(display);
    if (!compositor || !shm || !layer_shell) {
        fprintf(stderr, "pacpaper: the compositor needs wl_shm and wlr-layer-shell\n");
        return 1;
    }
    wl_display_roundtrip(display);   /* the monitors' names and sizes */

    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigset_t blocked, waiting;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGINT);
    sigaddset(&blocked, SIGTERM);
    sigaddset(&blocked, SIGHUP);
    sigprocmask(SIG_BLOCK, &blocked, &waiting);   /* only let through while waiting, so none is lost */
    int watch = watch_config();

    while (!quit) {
        while (wl_display_prepare_read(display) != 0) wl_display_dispatch_pending(display);
        if (wl_display_flush(display) < 0 && errno != EAGAIN) { wl_display_cancel_read(display); break; }
        struct pollfd fds[2] = { { .fd = wl_display_get_fd(display), .events = POLLIN }, { .fd = watch, .events = POLLIN } };
        int r = ppoll(fds, 2, NULL, &waiting);
        if (r < 0 || !(fds[0].revents & POLLIN)) wl_display_cancel_read(display);
        else if (wl_display_read_events(display) < 0) break;
        if (wl_display_dispatch_pending(display) < 0) break;
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        if (watch >= 0 && (fds[1].revents & POLLIN)) {
            /* only our own file: the folder is shared with every pac program, and their writes must not wake us up */
            char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
            ssize_t got;
            while ((got = read(watch, buf, sizeof buf)) > 0)
                for (char *p = buf; p < buf + got;) {
                    const struct inotify_event *e = (const struct inotify_event *)p;
                    if (e->len && ((e->wd == own_watch && strcmp(e->name, "pacpaper.conf") == 0) ||
                                   (e->wd == link_watch && strcmp(e->name, link_name) == 0))) reload = 1;
                    p += sizeof *e + e->len;
                }
        }
        if (reload) {
            reload = 0;
            if (watch >= 0) watch_link(watch);   /* the link may be new, or point elsewhere */
            load_config();
            draw_all();
        }
    }
    return 0;
}
