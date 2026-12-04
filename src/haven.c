#define _GNU_SOURCE
#include "haven.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HAVEN_SEARCH "https://wallhaven.cc/api/v1/search?q="
/* Appended to every search: a "-" in front of a word leaves it out, and the category is "general" only (100). */
#define HAVEN_FAMILY " " HAVEN_EXCLUDE

bool haven_search_url(const char *query, int width, int height, const char *color, char *out, size_t size) {
    size_t o = 0, n = strlen(HAVEN_SEARCH);
    if (size < n + 1) return false;
    memcpy(out, HAVEN_SEARCH, n + 1);
    o = n;
    char text[HAVEN_QUERY_MAX * 4 + sizeof HAVEN_FAMILY];
    if (snprintf(text, sizeof text, "%s%s", query, HAVEN_FAMILY) >= (int)sizeof text) return false;
    const char *start = text + strspn(text, " ");
    for (const unsigned char *q = (const unsigned char *)start; *q; q++) {
        bool plain = isalnum(*q) || *q == '-' || *q == '_' || *q == '.' || *q == '~';
        if (o + (plain ? 1 : 3) + 1 > size) return false;
        if (plain) out[o++] = (char)*q;
        else o += (size_t)sprintf(out + o, "%%%02X", *q);
    }
    out[o] = '\0';
    int k = 0;
    if (width > 0 && height > 0) k = snprintf(out + o, size - o, "&resolutions=%dx%d", width, height);
    if (k < 0 || (size_t)k >= size - o) return false;
    o += (size_t)k;
    if (color) {
        for (const char *c = color; *c; c++)
            if (!isxdigit((unsigned char)*c)) return false;
        if (strlen(color) != 6) return false;
        k = snprintf(out + o, size - o, "&colors=%s", color);
        if (k < 0 || (size_t)k >= size - o) return false;
        o += (size_t)k;
    }
    k = snprintf(out + o, size - o, "&sorting=%s&categories=100", *query ? "relevance" : "favorites");
    return k >= 0 && (size_t)k < size - o;
}

/* The string after `"key":` in [p, end), unescaped (a \uXXXX is refused: no address has one). The pattern with its quotes
 * cannot be inside another string of the text, where a quote is always written \". */
static const char *find_string(const char *p, const char *end, const char *key, char *out, size_t size) {
    char pat[24];
    int n = snprintf(pat, sizeof pat, "\"%s\":\"", key);
    if (n < 0 || (size_t)n >= sizeof pat) return NULL;
    const char *q = p;
    for (;; q++) {
        q = memchr(q, '"', (size_t)(end - q));
        if (!q || (size_t)(end - q) < (size_t)n) return NULL;
        if (memcmp(q, pat, (size_t)n) == 0) break;
    }
    q += n;
    size_t o = 0;
    for (; q < end && *q != '"'; q++) {
        char c = *q;
        if (c == '\\') {
            if (++q >= end || *q == 'u') return NULL;
            c = *q == 'n' || *q == 't' || *q == 'r' || *q == 'b' || *q == 'f' ? ' ' : *q;
        }
        if ((unsigned char)c < 0x20 || o + 1 >= size) return NULL;
        out[o++] = c;
    }
    if (q >= end) return NULL;
    out[o] = '\0';
    return q;
}

static bool https_ok(const char *s) {
    if (strncmp(s, "https://", 8) != 0 || !s[8]) return false;
    for (; *s; s++)
        if (!isgraph((unsigned char)*s)) return false;   /* no space: it is one argument of curl */
    return true;
}

static bool one(const char *p, const char *end, HavenResult *r) {
    char type[32];
    memset(r, 0, sizeof *r);
    if (!find_string(p, end, "id", r->id, sizeof r->id) || !r->id[0]) return false;
    for (const char *c = r->id; *c; c++)
        if (!isalnum((unsigned char)*c)) return false;
    if (!find_string(p, end, "file_type", type, sizeof type)) return false;
    if (strcmp(type, "image/jpeg") == 0) strcpy(r->ext, "jpg");
    else if (strcmp(type, "image/png") == 0) strcpy(r->ext, "png");
    else return false;
    if (!find_string(p, end, "path", r->path, sizeof r->path) || !https_ok(r->path)) return false;
    if (!find_string(p, end, "small", r->thumb, sizeof r->thumb) || !https_ok(r->thumb)) return false;
    const char *c = memmem(p, (size_t)(end - p), "\"colors\":[", 10);
    if (c) {
        c += 10;
        while (c < end && *c != ']' && r->ncolors < HAVEN_COLORS_MAX) {
            if (*c == '"' && end - c >= 9 && c[1] == '#' && c[8] == '"') {
                char hex[7];
                memcpy(hex, c + 2, 6);
                hex[6] = '\0';
                bool ok = true;
                for (int i = 0; i < 6; i++) ok = ok && isxdigit((unsigned char)hex[i]);
                if (ok) r->colors[r->ncolors++] = (uint32_t)strtoul(hex, NULL, 16);
                c += 9;
            } else {
                c++;
            }
        }
    }
    return true;
}

int haven_parse(const char *json, HavenResult *out, int max) {
    const char *data = strstr(json, "\"data\":[");
    if (!data) return 0;
    const char *p = data + 8, *end = json + strlen(json);
    int count = 0;
    while (p < end && count < max) {
        while (p < end && *p != '{' && *p != ']') p++;
        if (p >= end || *p == ']') break;
        const char *start = p;
        int depth = 0;
        bool str = false;
        for (; p < end; p++) {   /* to the } that closes this object, not counting braces in strings */
            if (str) {
                if (*p == '\\') p++;
                else if (*p == '"') str = false;
            } else if (*p == '"') {
                str = true;
            } else if (*p == '{') {
                depth++;
            } else if (*p == '}' && --depth == 0) {
                break;
            }
        }
        if (p >= end) break;
        if (one(start, p, &out[count])) count++;
        p++;
    }
    return count;
}
