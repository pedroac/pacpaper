#define _GNU_SOURCE
#include "paper.h"
#include "palette.h"
#include "atomic_file.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

void paper_config_init(PaperConfig *c) {
    memset(c, 0, sizeof(*c));
    c->global.mode = PAPER_FILL;
}

PaperMode paper_choose_mode(unsigned iw, unsigned ih, bool has_alpha, unsigned sw, unsigned sh) {
    if (!sw || !sh || !iw || !ih) return PAPER_FILL;
    if (iw >= sw && ih >= sh) return PAPER_FILL;
    if (has_alpha) return PAPER_CENTER;
    bool large = (uint64_t)iw * 100 >= (uint64_t)sw * PAPER_LARGE_PERCENT && (uint64_t)ih * 100 >= (uint64_t)sh * PAPER_LARGE_PERCENT;
    /* the shapes are close when the cross products are: iw/ih against sw/sh */
    uint64_t a = (uint64_t)iw * sh, b = (uint64_t)ih * sw, diff = a > b ? a - b : b - a;
    bool close = diff * 100 <= b * PAPER_RATIO_PERCENT;
    return large && close ? PAPER_FILL : PAPER_CENTER;
}

bool paper_color_parse(const char *t, uint32_t *rgb) {
    uint8_t c[4];
    bool alpha;
    if (!pac_hex_color(t, c, &alpha) || alpha) return false;   /* #rgb or #rrggbb */
    *rgb = (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
    return true;
}

bool paper_picker_parse(const char *text, uint32_t *rgb) {
    if (!text) return false;
    while (isspace((unsigned char)*text)) text++;
    size_t n = strlen(text);
    while (n > 0 && isspace((unsigned char)text[n - 1])) n--;
    if (n == 0 || n > PAPER_PICKER_OUT_MAX) return false;
    char buf[PAPER_PICKER_OUT_MAX + 1];
    memcpy(buf, text, n);
    buf[n] = '\0';
    size_t digits = buf[0] == '#' ? n - 1 : n;
    if (digits == 8) buf[n - 2] = '\0';
    return paper_color_parse(buf, rgb);
}

bool paper_path_expand(const char *value, char *out, size_t size) {
    const char *home = getenv("HOME");
    int n;
    if (value[0] == '~' && value[1] == '/' && home && *home) n = snprintf(out, size, "%s/%s", home, value + 2);
    else n = snprintf(out, size, "%s", value);
    return n >= 0 && (size_t)n < size;
}

static PaperSetting *slot(PaperConfig *c, const char *name) {
    for (int i = 0; i < c->count; i++)
        if (strcmp(c->out[i].name, name) == 0) return &c->out[i].s;
    if (c->count >= PAPER_MAX_OUTPUTS || strlen(name) > PAPER_NAME_MAX) return NULL;
    strcpy(c->out[c->count].name, name);
    return &c->out[c->count++].s;
}

bool paper_config_handler(const char *key, const char *value, void *data) {
    PaperConfig *c = data;
    const char *dot = strchr(key, '.');
    size_t klen = dot ? (size_t)(dot - key) : strlen(key);
    PaperSetting *s = &c->global;
    if (dot) {
        if (!dot[1]) return false;
        if (!(s = slot(c, dot + 1))) return false;
    }
    if (klen == 9 && strncmp(key, "wallpaper", 9) == 0) {
        if (strlen(value) > PAPER_PATH_MAX) return false;
        strcpy(s->wallpaper, value);
        return true;
    }
    if (klen == 4 && strncmp(key, "mode", 4) == 0) {
        if (strcmp(value, "fill") == 0) s->mode = PAPER_FILL;
        else if (strcmp(value, "center") == 0) s->mode = PAPER_CENTER;
        else return false;
        s->has_mode = true;
        return true;
    }
    if (klen == 5 && strncmp(key, "color", 5) == 0) {
        if (!paper_color_parse(value, &s->color)) return false;
        s->has_color = true;
        return true;
    }
    return false;
}

void paper_config_for(const PaperConfig *c, const char *output, PaperSetting *out) {
    *out = c->global;
    for (int i = 0; output && i < c->count; i++) {
        if (strcmp(c->out[i].name, output) != 0) continue;
        const PaperSetting *o = &c->out[i].s;
        if (o->wallpaper[0]) strcpy(out->wallpaper, o->wallpaper);
        if (o->has_mode) { out->mode = o->mode; out->has_mode = true; }
        if (o->has_color) { out->color = o->color; out->has_color = true; }
    }
}

static int lock_open(void) {
    const char *dir = getenv("XDG_RUNTIME_DIR"), *display = getenv("WAYLAND_DISPLAY");
    if (!dir || dir[0] != '/') return -1;
    if (!display || !*display) display = "wayland-0";
    const char *slash = strrchr(display, '/');
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/pacpaper-%s.lock", dir, slash ? slash + 1 : display);
    if (n < 0 || (size_t)n >= sizeof path) return -1;
    return open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
}

bool paper_lock(void) {
    int fd = lock_open();
    if (fd < 0) return true;   /* nowhere to keep a lock: better a wallpaper than none */
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    if (fcntl(fd, F_SETLK, &l) == 0 || (errno != EACCES && errno != EAGAIN)) return true;   /* fd stays open: it holds the lock */
    close(fd);
    return false;
}

bool paper_running(void) {
    int fd = lock_open();
    if (fd < 0) return false;
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    bool held = fcntl(fd, F_GETLK, &l) == 0 && l.l_type != F_UNLCK;
    close(fd);
    return held;
}

int paper_list_add(PaperName *list, int n, int max, const char *name, bool dir, bool *cut) {
    int at = 0;
    while (at < n && (list[at].dir != dir ? list[at].dir : strcasecmp(list[at].name, name) <= 0)) at++;
    if (n == max) *cut = true;
    if (at >= max) return n;
    if (n == max) n--;   /* the last one makes room */
    memmove(&list[at + 1], &list[at], (size_t)(n - at) * sizeof list[0]);
    snprintf(list[at].name, sizeof list[at].name, "%s", name);
    list[at].dir = dir;
    return n + 1;
}

/* Whether the monitor has a base of its own. */
static bool has_own(const PaperConfig *c, const char *output, const char *base) {
    for (int i = 0; i < c->count; i++) {
        if (strcmp(c->out[i].name, output) != 0) continue;
        const PaperSetting *s = &c->out[i].s;
        if (strcmp(base, "wallpaper") == 0) return s->wallpaper[0] != '\0';
        return strcmp(base, "mode") == 0 ? s->has_mode : s->has_color;
    }
    return false;
}

static bool set_for(const char *path, const char *screen, const char *base, const char *value) {
    char key[PAPER_NAME_MAX + 16];
    int n = screen ? snprintf(key, sizeof key, "%s.%s", base, screen) : snprintf(key, sizeof key, "%s", base);
    return n > 0 && (size_t)n < sizeof key && paper_conf_set(path, key, value);
}

bool paper_conf_write(const char *path, const PaperConfig *conf, const char *screen, const char *base, const char *value,
                      char connected[][PAPER_NAME_MAX + 1], int nconnected) {
    if (!set_for(path, screen, base, value)) return false;
    for (int i = 0; !screen && i < nconnected; i++)
        if (has_own(conf, connected[i], base) && !set_for(path, connected[i], base, NULL)) return false;
    return true;
}

bool paper_value_ok(const char *value) {
    if (value[0] == '#' || strpbrk(value, "\r\n")) return false;
    for (const char *p = value; (p = strchr(p + (*p != '\0'), '#'));)
        if (isspace((unsigned char)p[-1])) return false;
    return true;
}

bool paper_conf_set(const char *path, const char *key, const char *value) {
    if (strpbrk(key, "\r\n=") || (value && !paper_value_ok(value))) return false;
    char real[PATH_MAX];
    struct stat link;
    if (lstat(path, &link) == 0 && S_ISLNK(link.st_mode)) {   /* a link (dotfiles): it stays, what it points to is rewritten */
        if (!realpath(path, real)) return false;
        path = real;
    }
    mode_t mode = 0;
    char *old = NULL;
    size_t len = 0;
    FILE *f = fopen(path, "re");
    if (f) {
        struct stat st;
        if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > PAPER_CONF_MAX) { fclose(f); return false; }
        mode = st.st_mode & 0777;
        old = malloc((size_t)st.st_size + 1);
        if (!old) { fclose(f); return false; }
        len = fread(old, 1, (size_t)st.st_size, f);
        old[len] = '\0';
        fclose(f);
    } else if (errno != ENOENT) {
        return false;
    }
    size_t cap = len + strlen(key) + (value ? strlen(value) : 0) + 8;
    char *out = malloc(cap);
    if (!out) { free(old); return false; }
    size_t o = 0, klen = strlen(key);
    bool done = false;
    for (size_t i = 0; i < len;) {
        size_t e = i;
        while (e < len && old[e] != '\n') e++;
        const char *line = old + i;
        size_t ll = e - i, j = 0;
        while (j < ll && (line[j] == ' ' || line[j] == '\t')) j++;
        size_t k = j + klen;
        while (k < ll && (line[k] == ' ' || line[k] == '\t')) k++;
        /* "wallpaper" must not match "wallpaper.DP-1": what follows the key is spaces and then '=' */
        bool mine = j + klen <= ll && line[j] != '#' && strncmp(line + j, key, klen) == 0 && k < ll && line[k] == '=';
        if (mine && !done) {
            done = true;
            if (value) o += (size_t)sprintf(out + o, "%s = %s\n", key, value);
        } else if (mine) {
            /* a second line for the same key is dropped: the last one would win and hide the new value */
        } else {
            memcpy(out + o, line, ll);
            o += ll;
            out[o++] = '\n';
        }
        i = e + 1;
    }
    if (!done && value) {
        if (o && out[o - 1] != '\n') out[o++] = '\n';
        o += (size_t)sprintf(out + o, "%s = %s\n", key, value);
    }
    bool ok = atomic_write(path, out, o);
    if (ok && mode) ok = chmod(path, mode) == 0;   /* atomic_write makes a private file */
    free(old);
    free(out);
    return ok;
}
