/* Unit tests: the settings, the pictures, the drawing and the wallhaven answers. No display, no network. */
#define _GNU_SOURCE
#include "config_file.h"
#include "haven.h"
#include "image.h"
#include "paper.h"
#include "render.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <png.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <jpeglib.h>
#include <unistd.h>
#include <webp/encode.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- pictures to decode: a w x h one, flat `rgb` with a square of `inner` in the middle (0: all flat) ---- */

static uint8_t *pixels(int w, int h, uint32_t rgb, uint32_t inner) {   /* B, G, R, A */
    uint8_t *p = malloc((size_t)w * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            bool mid = inner && x >= w / 4 && x < 3 * w / 4 && y >= h / 4 && y < 3 * h / 4;
            uint32_t c = mid ? inner : rgb;
            uint8_t *q = p + ((size_t)y * w + x) * 4;
            q[0] = c & 255; q[1] = c >> 8 & 255; q[2] = c >> 16 & 255; q[3] = 255;
        }
    return p;
}

static uint8_t *make_png(int w, int h, uint32_t rgb, uint32_t inner, size_t *size) {
    uint8_t *p = pixels(w, h, rgb, inner);
    png_image im = { .version = PNG_IMAGE_VERSION, .width = (png_uint_32)w, .height = (png_uint_32)h, .format = PNG_FORMAT_BGRA };
    png_alloc_size_t n = 0;
    png_image_write_to_memory(&im, NULL, &n, 0, p, 0, NULL);
    uint8_t *out = malloc(n);
    png_image_write_to_memory(&im, out, &n, 0, p, 0, NULL);
    *size = n;
    free(p);
    return out;
}

static uint8_t *make_jpeg(int w, int h, uint32_t rgb, size_t *size) {
    uint8_t *p = pixels(w, h, rgb, 0);
    struct jpeg_compress_struct c;
    struct jpeg_error_mgr e;
    c.err = jpeg_std_error(&e);
    jpeg_create_compress(&c);
    unsigned char *out = NULL;
    unsigned long n = 0;
    jpeg_mem_dest(&c, &out, &n);
    c.image_width = (JDIMENSION)w;
    c.image_height = (JDIMENSION)h;
    c.input_components = 4;
    c.in_color_space = JCS_EXT_BGRA;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, 90, TRUE);
    jpeg_start_compress(&c, TRUE);
    while (c.next_scanline < c.image_height) {
        JSAMPROW row = p + (size_t)c.next_scanline * w * 4;
        jpeg_write_scanlines(&c, &row, 1);
    }
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    free(p);
    *size = n;
    return out;
}

static uint8_t *make_webp(int w, int h, uint32_t rgb, size_t *size) {
    uint8_t *p = pixels(w, h, rgb, 0), *out = NULL;
    *size = WebPEncodeLosslessBGRA(p, w, h, w * 4, &out);
    free(p);
    return out;
}

static bool near(uint32_t a, uint32_t b, int tol) {
    for (int s = 0; s < 24; s += 8) {
        int d = (int)(a >> s & 255) - (int)(b >> s & 255);
        if (d > tol || d < -tol) return false;
    }
    return true;
}

static void test_image(void) {
    Image im;
    size_t n;
    uint8_t *d = make_png(40, 20, 0x336699, 0xff0000, &n);
    CHECK(image_decode(d, n, &im) && im.width == 40 && im.height == 20);
    CHECK(im.px[0] == 0xff336699 && im.px[10 * 40 + 20] == 0xffff0000);
    image_free(&im);
    CHECK(!image_decode(d, n / 2, &im));         /* cut short */
    CHECK(!image_decode(d, 7, &im));
    d[20] = 0xff; d[21] = 0xff; d[22] = 0xff;     /* a width in the header that is far too large (the check of the header is the chunk's) */
    CHECK(!image_decode(d, n, &im));              /* (its checksum is wrong as well) */
    free(d);

    d = make_jpeg(64, 48, 0x20a040, &n);
    CHECK(image_decode(d, n, &im) && im.width == 64 && im.height == 48 && near(im.px[5], 0x20a040, 6) && im.px[5] >> 24 == 255);
    image_free(&im);
    CHECK(!image_decode(d, n / 3, &im) || (image_free(&im), true));   /* a cut JPEG may still show what was read; it must not crash */
    d[n / 2] ^= 0xff;
    if (image_decode(d, n, &im)) image_free(&im);   /* damaged: either way, no crash */
    free(d);

    d = make_webp(30, 30, 0xaa5500, &n);
    CHECK(image_decode(d, n, &im) && im.width == 30 && im.px[0] == 0xffaa5500);
    image_free(&im);
    CHECK(!image_decode(d, n - 10, &im));
    WebPFree(d);

    {   /* a preview: smaller, the same shape, and far from a crash for the odd ones */
        char path[] = "/tmp/pacpaper-thumb-XXXXXX";
        int fd = mkstemp(path);
        uint8_t *j = make_jpeg(800, 400, 0x204060, &n);
        CHECK(fd >= 0 && write(fd, j, n) == (ssize_t)n);
        close(fd);
        CHECK(image_load_thumb(path, 100, &im) && im.width <= 100 && im.height <= 100 && im.width == 2 * im.height && near(im.px[3], 0x204060, 6));
        image_free(&im);
        CHECK(image_load_thumb(path, 1000, &im) && im.width == 800);   /* never made larger */
        image_free(&im);
        CHECK(!image_load_thumb(path, 0, &im));
        free(j);
        unlink(path);
        uint8_t *g = make_png(33, 7, 0x102030, 0, &n);
        strcpy(path, "/tmp/pacpaper-thumb-XXXXXX");
        fd = mkstemp(path);
        CHECK(fd >= 0 && write(fd, g, n) == (ssize_t)n);
        close(fd);
        CHECK(image_load_thumb(path, 10, &im) && im.width == 10 && im.height == 2 && im.px[0] == 0xff102030);
        image_free(&im);
        free(g);
        unlink(path);
    }
    CHECK(!image_decode((const uint8_t *)"GIF89a......", 12, &im));
    CHECK(!image_decode((const uint8_t *)"", 0, &im));
    CHECK(!image_load("/nonexistent/file.png", &im));
    CHECK(!image_load("/dev/zero", &im));         /* not a regular file */
    CHECK(!image_load("/tmp", &im));
}

static void test_edge(void) {
    Image im;
    size_t n;
    uint8_t *d = make_png(40, 30, 0x102030, 0xffffff, &n);   /* a subject on a flat color */
    uint32_t c = 0;
    CHECK(image_decode(d, n, &im) && image_edge_average(&im, &c) && c == 0x102030 && !image_has_alpha(&im));
    image_free(&im);
    free(d);
    d = make_png(40, 30, 0x000000, 0, &n);
    CHECK(image_decode(d, n, &im));
    for (int x = 0; x < 40; x++) im.px[x] = 0xffffffff;      /* the top edge white */
    CHECK(image_edge_average(&im, &c));                      /* averaged, not refused: 40 white of 40 + 40 + 28 + 28 edge pixels */
    CHECK((c & 255) == (uint32_t)(255 * 40 / 136) && c == (c & 255) * 0x010101);
    im.px[5] = 0x00000000;                                   /* a transparent pixel is not counted */
    CHECK(image_has_alpha(&im) && image_edge_average(&im, &c));
    for (size_t i = 0; i < 40 * 30; i++) im.px[i] = 0x80808080;
    CHECK(!image_edge_average(&im, &c));                     /* nothing opaque around it */
    image_free(&im);
    free(d);
    Image one = { 1, 1, (uint32_t[]){ 0xff123456 } };
    CHECK(image_edge_average(&one, &c) && c == 0x123456);
    Image none = { 0, 0, NULL };
    CHECK(!image_edge_average(&none, &c));
}

static void test_mode(void) {
    CHECK(paper_choose_mode(1920, 1080, false, 1920, 1080) == PAPER_FILL);   /* as large as the screen */
    CHECK(paper_choose_mode(3840, 2160, true, 1920, 1080) == PAPER_FILL);    /* larger, even with transparency */
    CHECK(paper_choose_mode(4000, 1200, false, 1920, 1080) == PAPER_FILL);   /* covers it in both ways */
    CHECK(paper_choose_mode(1900, 1000, true, 1920, 1080) == PAPER_CENTER);  /* a little smaller, but with transparency */
    CHECK(paper_choose_mode(1600, 900, false, 1920, 1080) == PAPER_FILL);    /* large and the same shape */
    CHECK(paper_choose_mode(1600, 900, false, 2560, 1440) == PAPER_FILL);    /* 62% of the screen: large enough */
    CHECK(paper_choose_mode(1280, 720, false, 2560, 1440) == PAPER_CENTER);  /* half: it would be blown up twice */
    CHECK(paper_choose_mode(1500, 1000, false, 1920, 1080) == PAPER_CENTER); /* large, but a different shape */
    CHECK(paper_choose_mode(400, 225, false, 1920, 1080) == PAPER_CENTER);   /* too small, though the same shape */
    CHECK(paper_choose_mode(64, 64, false, 1920, 1080) == PAPER_CENTER);
    CHECK(paper_choose_mode(64, 64, false, 0, 0) == PAPER_FILL);             /* the screen is not known */
    CHECK(paper_choose_mode(1900, 1000, false, 1920, 1080) == PAPER_FILL);   /* 7% off the shape: a little is cut */
}

static void test_render(void) {
    uint32_t out[100 * 60];
    Image im = { 20, 20, malloc(20 * 20 * 4) };
    for (int i = 0; i < 400; i++) im.px[i] = 0xffff0000;
    CHECK(render_paper(out, 100, 60, 400, NULL, PAPER_FILL, 0x112233));   /* only a color */
    CHECK((out[0] & 0xffffff) == 0x112233 && (out[5999] & 0xffffff) == 0x112233);
    CHECK(render_paper(out, 100, 60, 400, &im, PAPER_CENTER, 0x112233));   /* a red square in the middle */
    CHECK((out[30 * 100 + 50] & 0xffffff) == 0xff0000 && (out[0] & 0xffffff) == 0x112233 && (out[30 * 100 + 30] & 0xffffff) == 0x112233);
    CHECK((out[30 * 100 + 41] & 0xffffff) == 0xff0000 && (out[30 * 100 + 38] & 0xffffff) == 0x112233);
    CHECK(render_paper(out, 100, 60, 400, &im, PAPER_FILL, 0x112233));     /* covers everything */
    CHECK((out[0] & 0xffffff) == 0xff0000 && (out[5999] & 0xffffff) == 0xff0000 && (out[30 * 100] & 0xffffff) == 0xff0000);
    free(im.px);

    /* Made much smaller, a fine pattern is averaged, not aliased: stripes of black and white become gray. */
    Image big = { 400, 400, malloc(400 * 400 * 4) };
    for (int y = 0; y < 400; y++)
        for (int x = 0; x < 400; x++) big.px[y * 400 + x] = (x & 1) ? 0xffffffff : 0xff000000;
    uint32_t small[50 * 50];
    CHECK(render_paper(small, 50, 50, 200, &big, PAPER_FILL, 0));
    int g = (int)(small[25 * 50 + 25] & 255);
    CHECK(g > 100 && g < 156);
    free(big.px);
    CHECK(render_paper(out, 100, 60, 400, NULL, PAPER_CENTER, 0));
}

static void test_settings(void) {
    uint32_t c;
    CHECK(paper_color_parse("#1e1e2e", &c) && c == 0x1e1e2e);
    CHECK(paper_color_parse("FFAA00", &c) && c == 0xffaa00);
    CHECK(paper_color_parse("#fa0", &c) && c == 0xffaa00);
    CHECK(!paper_color_parse("#12345", &c) && !paper_color_parse("#gggggg", &c) && !paper_color_parse("", &c) && !paper_color_parse(NULL, &c));
    CHECK(!paper_color_parse("/home/a/b.png", &c));
    CHECK(paper_picker_parse("#336699\n", &c) && c == 0x336699);
    CHECK(paper_picker_parse(" #e8742c99 \n", &c) && c == 0xe8742c);
    CHECK(paper_picker_parse("fa0", &c) && c == 0xffaa00);
    CHECK(!paper_picker_parse("", &c) && !paper_picker_parse("\n", &c) && !paper_picker_parse(NULL, &c));
    CHECK(!paper_picker_parse("#12345678901234567890123456789012345", &c) && !paper_picker_parse("#1234567", &c) && !paper_picker_parse("#zzzzzzzz", &c));

    PaperConfig cfg;
    PaperSetting s;
    paper_config_init(&cfg);
    CHECK(paper_config_handler("wallpaper", "/a/b.png", &cfg));
    CHECK(paper_config_handler("mode", "center", &cfg));
    CHECK(paper_config_handler("color", "#101010", &cfg));
    CHECK(paper_config_handler("wallpaper.DP-1", "#ff0000", &cfg));
    CHECK(paper_config_handler("mode.DP-1", "fill", &cfg));
    CHECK(!paper_config_handler("mode", "stretch", &cfg) && !paper_config_handler("color", "red", &cfg));
    CHECK(!paper_config_handler("size", "5", &cfg) && !paper_config_handler("wallpaper.", "x", &cfg));
    paper_config_for(&cfg, "HDMI-A-1", &s);
    CHECK(strcmp(s.wallpaper, "/a/b.png") == 0 && s.mode == PAPER_CENTER && s.color == 0x101010);
    paper_config_for(&cfg, "DP-1", &s);
    CHECK(strcmp(s.wallpaper, "#ff0000") == 0 && s.mode == PAPER_FILL && s.color == 0x101010);   /* its own over the global */
    paper_config_for(&cfg, NULL, &s);
    CHECK(strcmp(s.wallpaper, "/a/b.png") == 0);
    char many[32];
    for (int i = 0; i < PAPER_MAX_OUTPUTS + 2; i++) {
        snprintf(many, sizeof many, "color.M%d", i);
        CHECK(paper_config_handler(many, "#000", &cfg) == (i < PAPER_MAX_OUTPUTS - 1));   /* DP-1 has one place already */
    }
    char longpath[PAPER_PATH_MAX + 10];
    memset(longpath, 'a', sizeof longpath - 1);
    longpath[sizeof longpath - 1] = '\0';
    CHECK(!paper_config_handler("wallpaper", longpath, &cfg));

    setenv("HOME", "/home/test", 1);
    char p[64];
    CHECK(paper_path_expand("~/x.png", p, sizeof p) && strcmp(p, "/home/test/x.png") == 0);
    CHECK(paper_path_expand("/x/~/y", p, sizeof p) && strcmp(p, "/x/~/y") == 0);
    CHECK(!paper_path_expand("~/0123456789012345678901234567890123456789012345678901234567890123456789", p, sizeof p));
}

static char *slurp(const char *path) {
    FILE *f = fopen(path, "r");
    static char buf[4096];
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = '\0';
    return buf;
}

static void test_conf_set(void) {
    char dir[] = "/tmp/pacpaper-test-XXXXXX", path[128];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/pacpaper.conf", dir);
    CHECK(paper_conf_set(path, "wallpaper", "/a.png"));                      /* a file that is not there is made */
    CHECK(strcmp(slurp(path), "wallpaper = /a.png\n") == 0);
    FILE *f = fopen(path, "w");
    fputs("# my wallpaper\nwallpaper.DP-1 = /one.png\n  wallpaper = /old.png\nmode = fill\n#wallpaper = /commented.png\nwallpaper=/dup.png", f);
    fclose(f);
    CHECK(!paper_conf_set(path, "wallpaper", "#102030"));   /* "#" starts a comment in the file */
    CHECK(paper_conf_set(path, "wallpaper", "102030"));
    CHECK(strcmp(slurp(path), "# my wallpaper\nwallpaper.DP-1 = /one.png\nwallpaper = 102030\nmode = fill\n#wallpaper = /commented.png\n") == 0);
    CHECK(paper_conf_set(path, "color", "ffffff"));                         /* added at the end */
    CHECK(strstr(slurp(path), "commented.png\ncolor = ffffff\n") != NULL);
    CHECK(paper_conf_set(path, "mode", NULL));                               /* removed */
    CHECK(strstr(slurp(path), "mode") == NULL && strstr(slurp(path), "wallpaper.DP-1") != NULL);
    CHECK(!paper_conf_set(path, "wallpaper", "a\nmode = center"));           /* no second line smuggled in */
    CHECK(!paper_conf_set(path, "wall\npaper", "x"));
    CHECK(strstr(slurp(path), "center") == NULL);
    CHECK(!paper_conf_set("/nonexistent-dir/x.conf", "mode", "fill"));
    unlink(path);
    rmdir(dir);
}

static void test_conf_link_and_hash(void) {
    char dir[] = "/tmp/pacpaper-test-XXXXXX", path[128], target[128];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/pacpaper.conf", dir);
    snprintf(target, sizeof target, "%s/dotfile", dir);
    CHECK(paper_conf_set(path, "wallpaper", "/photo#2.jpg"));                /* a "#" inside a word is no comment */
    CHECK(strcmp(slurp(path), "wallpaper = /photo#2.jpg\n") == 0);
    PaperConfig read;
    paper_config_init(&read);
    CHECK(pac_config_load_file("test", path, paper_config_handler, &read) == 0);
    CHECK(strcmp(read.global.wallpaper, "/photo#2.jpg") == 0);               /* and it is read back whole */
    CHECK(!paper_conf_set(path, "wallpaper", "/a #2.jpg"));
    CHECK(!paper_conf_set(path, "wallpaper", "/a\t#2.jpg"));
    CHECK(paper_value_ok("") && !paper_value_ok("#"));
    CHECK(rename(path, target) == 0 && symlink(target, path) == 0 && chmod(target, 0644) == 0);
    CHECK(paper_conf_set(path, "mode", "fill"));
    struct stat st;
    CHECK(lstat(path, &st) == 0 && S_ISLNK(st.st_mode));                     /* the link stays */
    CHECK(stat(target, &st) == 0 && (st.st_mode & 0777) == 0644);
    CHECK(strstr(slurp(target), "mode = fill") != NULL);
    unlink(target);
    CHECK(!paper_conf_set(path, "mode", "fill"));                             /* a link to nothing is left alone */
    CHECK(lstat(path, &st) == 0 && S_ISLNK(st.st_mode));
    unlink(path);
    rmdir(dir);
}

static void test_conf_all_screens(void) {
    char dir[] = "/tmp/pacpaper-test-XXXXXX", path[128];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/pacpaper.conf", dir);
    FILE *f = fopen(path, "w");
    fputs("wallpaper.DP-1 = /one.png\nmode.DP-1 = center\nwallpaper.HDMI-1 = /away.png\n", f);
    fclose(f);
    PaperConfig c;
    paper_config_init(&c);
    CHECK(paper_config_handler("wallpaper.DP-1", "/one.png", &c) && paper_config_handler("mode.DP-1", "center", &c));
    CHECK(paper_config_handler("wallpaper.HDMI-1", "/away.png", &c));
    char mon[2][PAPER_NAME_MAX + 1] = { "DP-1", "DP-2" };
    CHECK(paper_conf_write(path, &c, NULL, "wallpaper", "/all.png", mon, 2));
    const char *now = slurp(path);
    CHECK(strstr(now, "wallpaper.DP-1") == NULL && strstr(now, "wallpaper = /all.png") != NULL);
    CHECK(strstr(now, "mode.DP-1") != NULL && strstr(now, "wallpaper.HDMI-1") != NULL);   /* other keys, and monitors that are away */
    CHECK(paper_conf_write(path, &c, "DP-2", "wallpaper", "/two.png", mon, 2));
    CHECK(strstr(slurp(path), "wallpaper.DP-2 = /two.png") != NULL);
    unlink(path);
    rmdir(dir);
}

/* pacpaperconf runs the program that "color_picker" names: no settings file of the current folder may be one it reads. */
static void test_no_folder_settings(void) {
    char path[300];
    CHECK(!pac_config_path(NULL, "pacpaperconf", 2, path, sizeof path));
}

static void test_list(void) {
    PaperName l[3];
    bool cut = false;
    int n = paper_list_add(l, 0, 3, "c.png", false, &cut);
    n = paper_list_add(l, n, 3, "B.png", false, &cut);
    n = paper_list_add(l, n, 3, "d.png", false, &cut);
    CHECK(n == 3 && !cut && strcmp(l[0].name, "B.png") == 0 && strcmp(l[2].name, "d.png") == 0);
    n = paper_list_add(l, n, 3, "z", true, &cut);                              /* a folder that comes late is kept */
    CHECK(n == 3 && cut && l[0].dir && strcmp(l[0].name, "z") == 0 && strcmp(l[2].name, "c.png") == 0);
    n = paper_list_add(l, n, 3, "y.png", false, &cut);
    CHECK(n == 3 && strcmp(l[2].name, "c.png") == 0);
}

static void test_lock(void) {
    char dir[] = "/tmp/pacpaper-test-XXXXXX", path[128];
    CHECK(mkdtemp(dir) != NULL);
    setenv("XDG_RUNTIME_DIR", dir, 1);
    setenv("WAYLAND_DISPLAY", "wayland-test", 1);
    CHECK(!paper_running());
    int up[2], down[2];
    CHECK(pipe(up) == 0 && pipe(down) == 0);
    fflush(NULL);
    pid_t child = fork();
    if (child == 0) {   /* the first wallpaper program: it holds the lock until told to go */
        close(down[1]);
        char ok = paper_lock();
        if (write(up[1], &ok, 1) == 1 && read(down[0], &ok, 1) < 0) {}
        _exit(0);
    }
    char ok = 0;
    CHECK(read(up[0], &ok, 1) == 1 && ok);
    CHECK(paper_running());
    CHECK(!paper_lock());
    close(down[1]);
    waitpid(child, NULL, 0);
    CHECK(!paper_running());                                                    /* gone with its process, the file stays */
    close(up[0]); close(up[1]); close(down[0]);
    snprintf(path, sizeof path, "%s/pacpaper-wayland-test.lock", dir);
    unlink(path);
    rmdir(dir);
}

static void test_haven(void) {
    char url[512];
    CHECK(haven_search_url("earth nasa", 1920, 1080, NULL, url, sizeof url));
    CHECK(strcmp(url, "https://wallhaven.cc/api/v1/search?q=earth%20nasa%20-smoking%20-sexy%20-scary&resolutions=1920x1080&sorting=relevance&categories=100") == 0);
    CHECK(haven_search_url("a&b=c#", 0, 0, "663399", url, sizeof url));
    CHECK(strcmp(url, "https://wallhaven.cc/api/v1/search?q=a%26b%3Dc%23%20-smoking%20-sexy%20-scary&colors=663399&sorting=relevance&categories=100") == 0);
    CHECK(haven_search_url("", 1920, 1080, NULL, url, sizeof url));
    CHECK(strcmp(url, "https://wallhaven.cc/api/v1/search?q=-smoking%20-sexy%20-scary&resolutions=1920x1080&sorting=favorites&categories=100") == 0);
    CHECK(!haven_search_url("x", 1, 1, "66339", url, sizeof url) && !haven_search_url("x", 1, 1, "66339g", url, sizeof url));
    CHECK(!haven_search_url("a long query", 1920, 1080, NULL, url, 60));

    const char *json =
        "{\"data\":[{\"id\":\"4g9glq\",\"url\":\"https:\\/\\/wallhaven.vip\\/w\\/4g9glq\",\"source\":\"\",\"purity\":\"sfw\",\"file_type\":\"image\\/jpeg\","
        "\"colors\":[\"#333399\",\"#424153\",\"#663399\"],\"path\":\"https:\\/\\/w.wallhaven.vip\\/full\\/4g\\/wallhaven-4g9glq.jpg\","
        "\"thumbs\":{\"large\":\"https:\\/\\/th.wallhaven.vip\\/lg\\/4g\\/4g9glq.jpg\",\"original\":\"x\",\"small\":\"https:\\/\\/th.wallhaven.vip\\/small\\/4g\\/4g9glq.jpg\"}},"
        /* a source that tries to look like fields, a http address, an id with a slash, a type that is not a picture */
        "{\"id\":\"nm87j9\",\"source\":\"x\\\",\\\"path\\\":\\\"https:\\/\\/evil\\/\",\"file_type\":\"image\\/png\",\"colors\":[],\"path\":\"https:\\/\\/w.wallhaven.vip\\/full\\/nm\\/wallhaven-nm87j9.png\","
        "\"thumbs\":{\"small\":\"https:\\/\\/th.wallhaven.vip\\/small\\/nm\\/nm87j9.jpg\"}},"
        "{\"id\":\"bad1\",\"file_type\":\"image\\/png\",\"path\":\"http:\\/\\/w.example\\/a.png\",\"thumbs\":{\"small\":\"https:\\/\\/t\\/a.jpg\"}},"
        "{\"id\":\"..\\/x\",\"file_type\":\"image\\/png\",\"path\":\"https:\\/\\/a\\/b.png\",\"thumbs\":{\"small\":\"https:\\/\\/t\\/a.jpg\"}},"
        "{\"id\":\"gif1\",\"file_type\":\"image\\/gif\",\"path\":\"https:\\/\\/a\\/b.gif\",\"thumbs\":{\"small\":\"https:\\/\\/t\\/a.jpg\"}},"
        "{\"id\":\"sp\",\"file_type\":\"image\\/png\",\"path\":\"https:\\/\\/a\\/b c.png\",\"thumbs\":{\"small\":\"https:\\/\\/t\\/a.jpg\"}}"
        "],\"meta\":{\"query\":\"earth nasa\"}}";
    HavenResult r[8];
    int n = haven_parse(json, r, 8);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(strcmp(r[0].id, "4g9glq") == 0 && strcmp(r[0].ext, "jpg") == 0);
        CHECK(strcmp(r[0].path, "https://w.wallhaven.vip/full/4g/wallhaven-4g9glq.jpg") == 0);
        CHECK(strcmp(r[0].thumb, "https://th.wallhaven.vip/small/4g/4g9glq.jpg") == 0);
        CHECK(r[0].ncolors == 3 && r[0].colors[0] == 0x333399 && r[0].colors[2] == 0x663399);
        CHECK(strcmp(r[1].id, "nm87j9") == 0 && strcmp(r[1].ext, "png") == 0 && r[1].ncolors == 0);
        CHECK(strstr(r[1].path, "evil") == NULL);
    }
    CHECK(haven_parse(json, r, 1) == 1);

    /* An answer as wallhaven sent it. */
    FILE *f = fopen("tests/wallhaven.json", "r");
    static char real[8192];
    size_t got = f ? fread(real, 1, sizeof real - 1, f) : 0;
    if (f) fclose(f);
    real[got] = '\0';
    HavenResult q[24];
    int m = haven_parse(real, q, 24);
    CHECK(m == 4);
    if (m == 4) {
        CHECK(strcmp(q[1].id, "4xx26v") == 0 && q[1].colors[0] == 0x000000 && q[1].colors[2] == 0x663300 && q[1].ncolors == 5);
        CHECK(strcmp(q[3].thumb, "https://th.wallhaven.vip/small/01/017qqg.jpg") == 0 && strcmp(q[3].id, "017qqg") == 0);
        CHECK(strcmp(q[2].path, "https://w.wallhaven.vip/full/nm/wallhaven-nm87j9.jpg") == 0);
    }
    CHECK(haven_parse("", r, 8) == 0 && haven_parse("{\"data\":[]}", r, 8) == 0 && haven_parse("{\"data\":[{\"id\":\"a", r, 8) == 0);
    CHECK(haven_parse("{\"data\":[{{{{{", r, 8) == 0);
}

int main(void) {
    test_settings();
    test_conf_set();
    test_conf_link_and_hash();
    test_conf_all_screens();
    test_list();
    test_no_folder_settings();
    test_lock();
    test_image();
    test_edge();
    test_mode();
    test_render();
    test_haven();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
