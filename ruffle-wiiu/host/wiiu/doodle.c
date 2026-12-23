// Drawings made of lines (doodle.h).
//
// All of them lie one after another in g_words, without gaps: a line is three words (colour, layer and eraser; width;
// how many points) and then its points. The one being added to is kept last.
#include "doodle.h"
#include <stdio.h>
#include <string.h>

#define WORDS (96 * 1024) // (384 KB: a hundred thousand points, a few thousand to a careful drawing)
#define HEAD 3

static uint32_t g_words[WORDS];
static uint32_t g_top;    // words in use
static Doodle g_all[DOODLES];
static uint32_t g_serial, g_clock;
static uint32_t g_line;   // the line being added: its first word
static int g_adding = -1; // the drawing it's for, -1: none, or there's no room for more of it

void doodle_forget_all(void) {
    memset(g_all, 0, sizeof(g_all));
    g_top = 0;
    g_adding = -1;
}

int doodle_find(const char* key) {
    for (int i = 0; key[0] && i < DOODLES; i++)
        if (!strcmp(g_all[i].key, key)) return i;
    return -1;
}

Doodle* doodle_at(int d) {
    if (d < 0 || d >= DOODLES || !g_all[d].key[0]) return NULL;
    g_all[d].seen = ++g_clock;
    return &g_all[d];
}

static void close_gap(uint32_t at, uint32_t n) {
    memmove(g_words + at, g_words + at + n, (g_top - at - n) * sizeof(g_words[0]));
    g_top -= n;
    for (int i = 0; i < DOODLES; i++)
        if (g_all[i].at >= at + n) g_all[i].at -= n;
}

static void forget(int d) {
    uint32_t at = g_all[d].at, n = g_all[d].len;
    memset(&g_all[d], 0, sizeof(g_all[d]));
    if (n) close_gap(at, n);
}

// Throws out the one not looked at for longest (never `but`, nor one that shows). 0: there is none.
static int make_room(int but, int empty_too) {
    int oldest = -1;
    for (int i = 0; i < DOODLES; i++) {
        const Doodle* d = &g_all[i];
        if (i == but || !d->key[0] || d->on_page || (!d->len && !empty_too)) continue;
        if (oldest < 0 || d->seen < g_all[oldest].seen) oldest = i;
    }
    if (oldest < 0) return 0;
    forget(oldest);
    return 1;
}

int doodle_make(const char* key, int w, int h) {
    int d = doodle_find(key), on_page = d >= 0 && g_all[d].on_page;
    if (!key[0] || strlen(key) >= DOODLE_KEY) return -1;
    if (d >= 0) forget(d);
    for (int i = 0; d < 0 && i < DOODLES; i++)
        if (!g_all[i].key[0]) d = i;
    if (d < 0) {
        if (!make_room(-1, 1)) return -1;
        return doodle_make(key, w, h);
    }
    Doodle* o = &g_all[d];
    snprintf(o->key, sizeof(o->key), "%s", key);
    o->w = w < 1 ? 1 : w > 60000 ? 60000 : w;
    o->h = h < 1 ? 1 : h > 60000 ? 60000 : h;
    int most = o->w > o->h ? o->w : o->h;
    o->most = 0;
    o->steps = most <= 650 ? 100.0f : 65000.0f / (float)most; // (hundredths, as phones send them, if they fit in 16 bits)
    o->at = g_top;
    o->on_page = on_page;
    o->serial = ++g_serial;
    o->seen = ++g_clock;
    return d;
}

void doodle_show(const int* d, int n) {
    for (int i = 0; i < DOODLES; i++) g_all[i].on_page = 0;
    for (int i = 0; i < n; i++)
        if (doodle_at(d[i])) g_all[d[i]].on_page = 1;
}

const uint32_t* doodle_lines(const Doodle* d) {
    return g_words + d->at;
}

const uint32_t* doodle_next(const Doodle* d, const uint32_t* p, DoodleLine* line) {
    if (p >= g_words + d->at + d->len) return NULL;
    line->rgb = p[0] & 0xffffff;
    line->layer = (int)(p[0] >> 24 & 127);
    line->eraser = (int)(p[0] >> 31);
    line->weight = (float)p[1] / 100.0f;
    line->n = (int)p[2];
    line->p = p + HEAD;
    return line->p + line->n;
}

int doodle_points(const Doodle* d) {
    DoodleLine line;
    int n = 0;
    for (const uint32_t* p = doodle_lines(d); (p = doodle_next(d, p, &line));) n += line.n;
    return n;
}

static void reverse(uint32_t a, uint32_t b) { // words [a, b)
    while (a + 1 < b) {
        uint32_t t = g_words[a];
        g_words[a++] = g_words[--b];
        g_words[b] = t;
    }
}

// Moves a drawing behind all the others, where it can grow.
static void move_last(int d) {
    uint32_t at = g_all[d].at, n = g_all[d].len;
    if (at + n == g_top) return;
    if (n) {
        reverse(at, at + n);
        reverse(at + n, g_top);
        reverse(at, g_top);
        for (int i = 0; i < DOODLES; i++)
            if (i != d && g_all[i].at >= at + n) g_all[i].at -= n;
    }
    g_all[d].at = g_top - n;
}

static int add_word(int d, uint32_t w) {
    while (g_top >= WORDS) {
        uint32_t before = g_all[d].at;
        if (!make_room(d, 0)) return 0;
        g_line -= before - g_all[d].at;
    }
    g_words[g_top++] = w;
    g_all[d].len++;
    return 1;
}

void doodle_line(int d, uint32_t rgb, int eraser, int layer, float weight) {
    g_adding = -1;
    if (!doodle_at(d)) return;
    move_last(d);
    g_line = g_top;
    uint32_t w = weight > 0 && weight < 60000 ? (uint32_t)(weight * 100.0f + 0.5f) : 100;
    layer = layer < 0 ? 0 : layer > 127 ? 127 : layer;
    if (add_word(d, (rgb & 0xffffff) | (uint32_t)layer << 24 | (eraser ? 0x80000000u : 0)) && add_word(d, w) && add_word(d, 0)) {
        g_adding = d;
        return;
    }
    g_all[d].len -= g_top - g_line; // (not even its head fits)
    g_top = g_line;
}

uint32_t doodle_pack(float steps, float x, float y) {
    x = x * steps + 0.5f;
    y = y * steps + 0.5f;
    uint32_t px = !(x > 0) ? 0 : x < 65535.0f ? (uint32_t)x : 65535u, py = !(y > 0) ? 0 : y < 65535.0f ? (uint32_t)y : 65535u;
    return px << 16 | py;
}

void doodle_point(int d, float x, float y) {
    if (d != g_adding || d < 0) return;
    if (add_word(d, doodle_pack(g_all[d].steps, x, y))) g_words[g_line + 2]++;
    else g_adding = -1; // (what there is of it stays)
}

int doodle_end(int d) {
    if (d < 0 || d >= DOODLES || g_line < g_all[d].at || g_all[d].at + g_all[d].len < g_line + HEAD) return 0;
    uint32_t line = g_line;
    g_adding = -1;
    g_line = WORDS;
    if (!g_words[line + 2]) { // (a line without a point is none)
        g_all[d].len -= HEAD;
        g_top -= HEAD;
        return 0;
    }
    g_all[d].lines++;
    return 1;
}

int doodle_cut(int d, int line) {
    Doodle* o = doodle_at(d);
    if (!o || !o->lines) return 0;
    if (line < 0) line = o->lines - 1;
    if (line >= o->lines) return 0;
    uint32_t at = o->at;
    for (; line; line--) at += HEAD + g_words[at + 2];
    uint32_t n = HEAD + g_words[at + 2], x0 = 0xffff, y0 = 0xffff, x1 = 0, y1 = 0;
    float half = (float)g_words[at + 1] / 200.0f;
    for (uint32_t i = at + HEAD; i < at + n; i++) {
        uint32_t x = g_words[i] >> 16, y = g_words[i] & 0xffff;
        x0 = x < x0 ? x : x0;
        y0 = y < y0 ? y : y0;
        x1 = x > x1 ? x : x1;
        y1 = y > y1 ? y : y1;
    }
    o->cut[0] = (float)x0 / o->steps - half;
    o->cut[1] = (float)y0 / o->steps - half;
    o->cut[2] = (float)x1 / o->steps + half;
    o->cut[3] = (float)y1 / o->steps + half;
    close_gap(at, n);
    o->len -= n;
    o->lines--;
    o->before = o->serial;
    o->serial = ++g_serial;
    return 1;
}

static float px_of(uint32_t p) {
    return (float)(p >> 16);
}

static float py_of(uint32_t p) {
    return (float)(p & 0xffff);
}

// How far (squared) p is from the straight line between a and b.
static float off_line(uint32_t p, uint32_t a, uint32_t b) {
    float dx = px_of(b) - px_of(a), dy = py_of(b) - py_of(a), x = px_of(p) - px_of(a), y = py_of(p) - py_of(a);
    float len = dx * dx + dy * dy, t = len > 0 ? (x * dx + y * dy) / len : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    x -= t * dx;
    y -= t * dy;
    return x * x + y * y;
}

int doodle_thin(uint32_t* p, int n, float off) {
    static uint8_t keep[DOODLE_THIN];
    static uint16_t todo[DOODLE_THIN][2];
    int left = 0, more = 0;
    if (n > DOODLE_THIN) n = DOODLE_THIN;
    for (int i = 0; i < n; i++) // (a point twice in a row draws nothing on a phone)
        if (!i || p[i] != p[left - 1]) p[left++] = p[i];
    n = left;
    if (n < 3) return n;
    // Between two points that stay, the one furthest off the straight line stays too, if it's further off than that.
    memset(keep, 0, (size_t)n);
    keep[0] = keep[n - 1] = 1;
    todo[more][0] = 0;
    todo[more++][1] = (uint16_t)(n - 1);
    while (more) {
        int a = todo[--more][0], b = todo[more][1], at = -1;
        float most = off * off;
        for (int i = a + 1; i < b; i++) {
            float o = off_line(p[i], p[a], p[b]);
            if (o > most) most = o, at = i;
        }
        if (at < 0) continue;
        keep[at] = 1;
        if (at - a > 1) todo[more][0] = (uint16_t)a, todo[more++][1] = (uint16_t)at;
        if (b - at > 1) todo[more][0] = (uint16_t)at, todo[more++][1] = (uint16_t)b;
    }
    left = 0;
    for (int i = 0; i < n; i++)
        if (keep[i]) p[left++] = p[i];
    return left;
}
