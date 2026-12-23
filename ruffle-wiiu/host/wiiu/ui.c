// Game picker, drawn on the CPU into the screen texture (the Ruffle player isn't running yet).
// Look: an early-2000s math/Flash-games homepage - black page, chunky cartoon lettering with outlines,
// rows of bright geometric shapes, thick red/yellow/green box borders, ">>>>> heading <<<<<" arrows,
// oval and slanted buttons, blue underlined game names. (Our own title and art; the font is Chewy.)
// Menu music: see content/CREDITS.txt. Port by Charliebear31.
#include "ui.h"
#include "doodle.h"
#include "../rw_core.h"
#include "font_chewy.h"
#if __has_include("build_id.h") // (written by the CI workflow: which commit and run this is)
#include "build_id.h"
#endif
#ifndef BUILD_ID
#define BUILD_ID "local"
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- drawing primitives

static uint8_t* C;                  // canvas being drawn
static int CW = UI_W, CH = UI_H;    // its size (text sprites are drawn into small canvases)
static int g_sprite;                // drawing into a sprite: keep coverage in alpha ("over" compositing)

static void blend_px(int x, int y, uint32_t rgb, int a) {
    if ((unsigned)x >= (unsigned)CW || (unsigned)y >= (unsigned)CH || a <= 0) return;
    if (a > 255) a = 255;
    uint8_t* p = C + ((size_t)y * CW + x) * 4;
    if (g_sprite && a < 255) {
        // Straight-alpha "over": the sprite is later blended onto the screen with its alpha.
        int da = p[3], oa = a + (da * (255 - a) + 127) / 255;
        if (!da) { // (over nothing: just itself)
            p[0] = (uint8_t)(rgb >> 16); p[1] = (uint8_t)(rgb >> 8); p[2] = (uint8_t)rgb;
            p[3] = (uint8_t)a;
            return;
        }
        if (!oa) return;
        for (int k = 0; k < 3; k++) {
            int sc = (int)(rgb >> (16 - k * 8) & 255);
            p[k] = (uint8_t)((sc * a + p[k] * da * (255 - a) / 255) / oa);
        }
        p[3] = (uint8_t)oa;
        return;
    }
    if (a >= 255) {
        p[0] = (uint8_t)(rgb >> 16); p[1] = (uint8_t)(rgb >> 8); p[2] = (uint8_t)rgb;
    } else {
        p[0] = (uint8_t)(p[0] + (((int)(rgb >> 16 & 255) - p[0]) * a >> 8));
        p[1] = (uint8_t)(p[1] + (((int)(rgb >> 8 & 255) - p[1]) * a >> 8));
        p[2] = (uint8_t)(p[2] + (((int)(rgb & 255) - p[2]) * a >> 8));
    }
    p[3] = 255;
}

static void rect(int x, int y, int w, int h, uint32_t rgb, int a) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > CW ? CW : x + w, y1 = y + h > CH ? CH : y + h;
    if (a >= 255 && x1 > x0) {
        // Opaque: whole RGBA words (R G B 255 in memory = 0xRRGGBBFF on the big-endian console).
        uint8_t px[4] = { (uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, 255 };
        uint32_t word;
        memcpy(&word, px, 4);
        for (int yy = y0; yy < y1; yy++) {
            uint32_t* row = (uint32_t*)(C + ((size_t)yy * CW + x0) * 4);
            for (int xx = x0; xx < x1; xx++) *row++ = word;
        }
        return;
    }
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) blend_px(xx, yy, rgb, a);
}

// Outline of a rectangle, t pixels thick, inside (x, y, w, h).
static void frame(int x, int y, int w, int h, int t, uint32_t rgb) {
    rect(x, y, w, t, rgb, 255);
    rect(x, y + h - t, w, t, rgb, 255);
    rect(x, y, t, h, rgb, 255);
    rect(x + w - t, y, t, h, rgb, 255);
}

static void ellipse(float cx, float cy, float rx, float ry, uint32_t rgb, int a) {
    int x0 = (int)(cx - rx - 1), x1 = (int)(cx + rx + 1), y0 = (int)(cy - ry - 1), y1 = (int)(cy + ry + 1);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float dx = ((float)x + 0.5f - cx) / rx, dy = ((float)y + 0.5f - cy) / ry;
            // distance from the edge in pixels, roughly
            float d = (sqrtf(dx * dx + dy * dy) - 1.0f) * (rx < ry ? rx : ry);
            if (d > 0.5f) continue;
            blend_px(x, y, rgb, d > -0.5f ? (int)((float)a * (0.5f - d)) : a);
        }
}

// Filled convex polygon (shapes, slanted buttons), anti-aliased: per pixel row, 4 sub-rows each give a
// span whose exact horizontal overlap with every pixel is added up as coverage.
static void polygon(const float* xy, int n, uint32_t rgb, int a) {
    float miny = xy[1], maxy = xy[1], minx = xy[0], maxx = xy[0];
    for (int i = 1; i < n; i++) {
        miny = fminf(miny, xy[i * 2 + 1]); maxy = fmaxf(maxy, xy[i * 2 + 1]);
        minx = fminf(minx, xy[i * 2]); maxx = fmaxf(maxx, xy[i * 2]);
    }
    int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx);
    if (x0 < 0) x0 = 0;
    if (x1 > CW) x1 = CW;
    if (x1 <= x0) return;
    static float cov[UI_W + 2];
    for (int y = (int)floorf(miny); y <= (int)maxy; y++) {
        if (y < 0 || y >= CH) continue;
        memset(cov + x0, 0, sizeof(float) * (size_t)(x1 - x0 + 1));
        for (int s = 0; s < 4; s++) {
            float py = (float)y + 0.125f + 0.25f * (float)s;
            float lo = 1e9f, hi = -1e9f;
            for (int i = 0, j = n - 1; i < n; j = i++) {
                float xi = xy[i * 2], yi = xy[i * 2 + 1], xj = xy[j * 2], yj = xy[j * 2 + 1];
                if ((yi > py) == (yj > py)) continue;
                float x = (xj - xi) * (py - yi) / (yj - yi) + xi;
                lo = fminf(lo, x);
                hi = fmaxf(hi, x);
            }
            if (hi <= lo) continue;
            for (int x = (int)floorf(lo); x <= (int)hi; x++) {
                if (x < x0 || x >= x1) continue;
                float l = fmaxf(lo, (float)x), r = fminf(hi, (float)x + 1.0f);
                if (r > l) cov[x] += (r - l) * 0.25f;
            }
        }
        for (int x = x0; x < x1; x++)
            if (cov[x] > 0.0f) blend_px(x, y, rgb, (int)((float)a * fminf(cov[x], 1.0f)));
    }
}

// Regular polygon with `sides` corners around (cx, cy), first corner straight up.
static void regular(float cx, float cy, float r, int sides, uint32_t rgb) {
    float xy[16];
    for (int i = 0; i < sides && i < 8; i++) {
        float ang = -1.5707963f + 6.2831853f * (float)i / (float)sides;
        xy[i * 2] = cx + r * cosf(ang);
        xy[i * 2 + 1] = cy + r * sinf(ang);
    }
    polygon(xy, sides, rgb, 255);
}

// ---------------------------------------------------------------- lettering (Chewy)

#define NO_LINE 0xff000000u // outline colour meaning "no outline"

// One glyph mask (fill or outline) scaled by s, drawn with its cell's top-left at (x0, y0).
static void glyph_mask(const uint8_t* mask, const int16_t* gl, float x0, float y0, float s, uint32_t rgb, int alpha) {
    int dw = (int)ceilf((float)gl[1] * s), dh = (int)ceilf((float)CHEWY_H * s);
    int ox = (int)floorf(x0), oy = (int)floorf(y0);
    for (int dy = 0; dy < dh; dy++) {
        float v = ((float)dy + 0.5f) / s - 0.5f;
        int v0 = (int)floorf(v);
        float fv = v - (float)v0;
        for (int dx = 0; dx < dw; dx++) {
            float u = ((float)dx + 0.5f) / s - 0.5f;
            int u0 = (int)floorf(u);
            float fu = u - (float)u0;
            float sum = 0.0f;
            for (int k = 0; k < 4; k++) {
                int uu = u0 + (k & 1), vv = v0 + (k >> 1);
                if (uu < 0 || uu >= gl[1] || vv < 0 || vv >= CHEWY_H) continue;
                float wgt = ((k & 1) ? fu : 1.0f - fu) * ((k >> 1) ? fv : 1.0f - fv);
                sum += wgt * (float)mask[vv * CHEWY_STRIP_W + gl[0] + uu];
            }
            if (sum >= 1.0f) blend_px(ox + dx, oy + dy, rgb, (int)(sum * (float)alpha / 255.0f));
        }
    }
}

static const int16_t* glyph(char c) {
    unsigned char u = (unsigned char)c;
    return chewy_glyphs[(u < 32 || u > 126) ? '?' - 32 : u - 32];
}

// Width in pixels of s at size px (a capital letter is about 0.7 px tall).
static int ftext_w(const char* s, int px) {
    float sc = (float)px / (float)CHEWY_EM, w = 0.0f;
    for (; *s; s++) w += (float)glyph(*s)[3] * sc;
    return (int)(w + 0.5f);
}

// Text with its cell top at y: a drop shadow, an outline (unless NO_LINE) and the fill, drawn straight
// into the current canvas (slow: scaled from the masks).
static void ftext_raw(int x, int y, const char* s, int px, uint32_t fill, uint32_t line, int shadow) {
    float sc = (float)px / (float)CHEWY_EM;
    for (int pass = 0; pass < 3; pass++) {
        if (pass == 0 && !shadow) continue;
        if (pass == 1 && line == NO_LINE) continue;
        float pen = (float)x;
        for (const char* p = s; *p; p++) {
            const int16_t* gl = glyph(*p);
            float gx = pen + (float)gl[2] * sc;
            if (*p != ' ') {
                if (pass == 0) glyph_mask(line == NO_LINE ? chewy_fill : chewy_line, gl, gx + (float)shadow, (float)(y + shadow), sc, 0x000000, 170);
                else if (pass == 1) glyph_mask(chewy_line, gl, gx, (float)y, sc, line, 255);
                else glyph_mask(chewy_fill, gl, gx, (float)y, sc, fill, 255);
            }
            pen += (float)gl[3] * sc;
        }
    }
}

// Rendered strings are kept as small RGBA sprites (straight alpha) and only copied after the first time:
// scaling the masks for every string on every frame cost too much of the console's CPU for a 60 fps menu.
typedef struct {
    char key[160];
    int ox, w, h;      // sprite left edge relative to the pen x; size
    uint8_t* px;
    uint32_t used;
} TextSprite;
#define NSPRITES 192
static TextSprite g_spr[NSPRITES];
static uint32_t g_spr_clock;

static TextSprite* text_sprite(const char* s, int px, uint32_t fill, uint32_t line, int shadow) {
    char key[160];
    snprintf(key, sizeof(key), "%d|%06x|%08x|%d|%s", px, (unsigned)fill, (unsigned)line, shadow, s);
    g_spr_clock++;
    TextSprite* victim = &g_spr[0];
    for (int i = 0; i < NSPRITES; i++) {
        TextSprite* sp = &g_spr[i];
        if (sp->px && !strcmp(sp->key, key)) {
            sp->used = g_spr_clock;
            return sp;
        }
        if (!sp->px || sp->used < victim->used) victim = sp;
    }
    // Extents: glyph cells can reach left of the pen (outline) and past the last advance.
    float sc = (float)px / (float)CHEWY_EM, pen = 0.0f, lo = 0.0f, hi = 0.0f;
    for (const char* p = s; *p; p++) {
        const int16_t* gl = glyph(*p);
        lo = fminf(lo, pen + (float)gl[2] * sc);
        hi = fmaxf(hi, pen + (float)(gl[2] + gl[1]) * sc);
        pen += (float)gl[3] * sc;
    }
    int ox = (int)floorf(lo) - 1;
    int w = (int)ceilf(hi) - ox + shadow + 2, h = (int)ceilf((float)CHEWY_H * sc) + shadow + 2;
    uint8_t* buf = (uint8_t*)calloc((size_t)w * h, 4);
    if (!buf) return NULL;
    free(victim->px);
    snprintf(victim->key, sizeof(victim->key), "%s", key);
    victim->ox = ox;
    victim->w = w;
    victim->h = h;
    victim->px = buf;
    victim->used = g_spr_clock;
    uint8_t* saved = C;
    int sw = CW, sh = CH;
    C = buf;
    CW = w;
    CH = h;
    g_sprite = 1;
    ftext_raw(-ox, 0, s, px, fill, line, shadow);
    g_sprite = 0;
    C = saved;
    CW = sw;
    CH = sh;
    return victim;
}

static void ftext(int x, int y, const char* s, int px, uint32_t fill, uint32_t line, int shadow) {
    TextSprite* sp = text_sprite(s, px, fill, line, shadow);
    if (!sp) return;
    for (int yy = 0; yy < sp->h; yy++) {
        int dy = y + yy;
        if ((unsigned)dy >= (unsigned)CH) continue;
        const uint8_t* src = sp->px + (size_t)yy * sp->w * 4;
        uint8_t* dst = C + ((size_t)dy * CW) * 4;
        for (int xx = 0; xx < sp->w; xx++, src += 4) {
            int a = src[3], dx = x + sp->ox + xx;
            if (!a || (unsigned)dx >= (unsigned)CW) continue;
            uint8_t* p = dst + dx * 4;
            if (a == 255) {
                p[0] = src[0]; p[1] = src[1]; p[2] = src[2];
            } else {
                p[0] = (uint8_t)(p[0] + ((src[0] - p[0]) * a >> 8));
                p[1] = (uint8_t)(p[1] + ((src[1] - p[1]) * a >> 8));
                p[2] = (uint8_t)(p[2] + ((src[2] - p[2]) * a >> 8));
            }
            p[3] = 255;
        }
    }
}

static void ftext_c(int cx, int y, const char* s, int px, uint32_t fill, uint32_t line, int shadow) {
    ftext(cx - ftext_w(s, px) / 2, y, s, px, fill, line, shadow);
}

// Shortened with "..." to fit max_w.
static void ftext_fit(int x, int y, const char* s, int px, uint32_t fill, uint32_t line, int shadow, int max_w, int center) {
    char buf[96];
    snprintf(buf, sizeof(buf), "%s", s);
    size_t n = strlen(buf);
    while (n > 3 && ftext_w(buf, px) > max_w) {
        n--;
        buf[n] = 0;
        if (n > 3) memcpy(buf + n - 3, "...", 3);
    }
    if (center) ftext_c(x, y, buf, px, fill, line, shadow);
    else ftext(x, y, buf, px, fill, line, shadow);
}

// ---------------------------------------------------------------- theme

typedef struct { uint32_t red, yellow, green, blue, purple, orange, white, link, bg, sel; } Theme;
static const Theme THEMES[UI_THEME_COUNT] = {
    { 0xff1a1a, 0xffe600, 0x1ed31e, 0x1e8fff, 0xa21ec8, 0xff8c00, 0xffffff, 0x2a9dff, 0x000000, 0x0a2a0a },
    // Adobe Flash: the authoring program's dark grey panels, red accents, blue selections.
    { 0xe0261c, 0xf0f0f0, 0x4f9fe8, 0x3d6f9e, 0x5c5c5c, 0xe8822a, 0xffffff, 0x9cc8f0, 0x2b2b2b, 0x1d3a55 },
    // Halloween: pumpkin orange on a night sky.
    { 0xf26a0f, 0xffb81c, 0x8bd32a, 0x6b3fb8, 0x4d2a80, 0xff7a00, 0xf6f0dc, 0xc9a2ff, 0x120a22, 0x2a1440 },
};
static const Theme* T = &THEMES[0];
static int g_theme;

#define RED (T->red)
#define YELLOW (T->yellow)
#define GREEN (T->green)
#define BLUE (T->blue)
#define PURPLE (T->purple)
#define ORANGE (T->orange)
#define WHITE (T->white)
#define LINK_BLUE (T->link)
#define PAGE_BG (T->bg)

#define BRIGHT ((const uint32_t[]){ RED, YELLOW, GREEN, BLUE, PURPLE, ORANGE })
#define NBRIGHT 6

static uint32_t darker(uint32_t c, int pct) {
    return (uint32_t)(((c >> 16 & 255) * pct / 100) << 16 | ((c >> 8 & 255) * pct / 100) << 8 | (c & 255) * pct / 100);
}

// The plain page.
static void background(void) {
    rect(0, 0, UI_W, UI_H, PAGE_BG, 255);
}

// Rounded rectangle (opaque).
static void rrect(int x, int y, int w, int h, int r, uint32_t rgb) {
    rect(x, y + r, w, h - 2 * r, rgb, 255);
    for (int i = 0; i < r; i++) {
        float d = (float)r - (float)i - 0.5f;
        int in = r - (int)sqrtf((float)(r * r) - d * d);
        rect(x + in, y + i, w - 2 * in, 1, rgb, 255);
        rect(x + in, y + h - 1 - i, w - 2 * in, 1, rgb, 255);
    }
}

// Pixel art: one letter a pixel, '.' is see-through.
static void pixel_art(const char* const* rows, int n, int x, int y, int s, const uint32_t* pal, const char* keys) {
    for (int r = 0; r < n; r++)
        for (const char* p = rows[r]; *p; p++) {
            if (*p == '.') continue;
            const char* k = strchr(keys, *p);
            if (k) rect(x + (int)(p - rows[r]) * s, y + r * s, s, s, pal[k - keys], 255);
        }
}

// Darkens the whole canvas to a quarter (behind the settings / credits panels).
static void dim_all(void) {
    uint8_t keep[4] = { 0x3f, 0x3f, 0x3f, 0x00 }, alpha[4] = { 0, 0, 0, 255 };
    uint32_t mask, opaque;
    memcpy(&mask, keep, 4);
    memcpy(&opaque, alpha, 4);
    uint32_t* p = (uint32_t*)C;
    for (size_t i = 0; i < (size_t)UI_W * UI_H; i++) p[i] = ((p[i] >> 2) & mask) | opaque;
}

// One of the header shapes: 0 square, 1 circle, 2 triangle, 3 pentagon.
static void shape(int kind, float cx, float cy, float r, uint32_t rgb) {
    switch (kind) {
    case 0: rect((int)(cx - r * 0.85f), (int)(cy - r * 0.85f), (int)(r * 1.7f), (int)(r * 1.7f), rgb, 255); break;
    case 1: ellipse(cx, cy, r, r, rgb, 255); break;
    case 2: regular(cx, cy + r * 0.2f, r * 1.15f, 3, rgb); break;
    default: regular(cx, cy + r * 0.05f, r * 1.05f, 5, rgb); break;
    }
}

// ">>>>> text <<<<<" in red/yellow arrows, centered on cx.
static void arrow_heading(int cx, int y, const char* s, int px) {
    const char* r = ">>>>>";
    const char* l = "<<<<<";
    int aw = ftext_w(r, px), tw = ftext_w(s, px), gap = px / 2;
    int x = cx - (aw * 2 + tw + gap * 2) / 2;
    float sc = (float)px / (float)CHEWY_EM;
    for (int i = 0; i < 5; i++) {
        char ch[2] = { r[i], 0 };
        ftext(x, y, ch, px, i % 2 ? YELLOW : RED, NO_LINE, 2);
        x += (int)((float)glyph('>')[3] * sc);
    }
    x += gap;
    ftext(x, y, s, px, YELLOW, 0x000000, 3);
    x += tw + gap;
    for (int i = 0; i < 5; i++) {
        char ch[2] = { l[i], 0 };
        ftext(x, y, ch, px, i % 2 ? YELLOW : RED, NO_LINE, 2);
        x += (int)((float)glyph('<')[3] * sc);
    }
}

// Oval button with outlined yellow text.
static void oval_button(int x, int y, int w, int h, uint32_t rgb, const char* label, int px, int lit) {
    float cx = (float)x + (float)w / 2, cy = (float)y + (float)h / 2;
    if (lit) ellipse(cx, cy, (float)w / 2 + 5, (float)h / 2 + 5, WHITE, 255);
    ellipse(cx + 3, cy + 4, (float)w / 2, (float)h / 2, 0x000000, 160);
    ellipse(cx, cy, (float)w / 2, (float)h / 2, rgb, 255);
    ellipse(cx, cy - (float)h * 0.18f, (float)w * 0.40f, (float)h * 0.22f, WHITE, 40); // shine
    ftext_c((int)cx, (int)(cy - (float)px * 0.80f), label, px, YELLOW, 0x000000, 2);
}

// Slanted button (a trapezoid), the kind stacked down the sides of those old pages.
static void slant_button(int x, int y, int w, int h, uint32_t rgb, int left_high) {
    int k = h / 4;
    float xy[8] = { (float)x, (float)(y + (left_high ? 0 : k)), (float)(x + w), (float)(y + (left_high ? k : 0)),
                    (float)(x + w), (float)(y + h - (left_high ? k : 0)), (float)x, (float)(y + h - (left_high ? 0 : k)) };
    float sh[8];
    for (int i = 0; i < 8; i++) sh[i] = xy[i] + 4.0f;
    polygon(sh, 4, 0x000000, 150);
    polygon(xy, 4, rgb, 255);
}

static void dirty_add(int x, int y, int w, int h);
static void copy_rect(uint8_t* to, const uint8_t* from, int x, int y, int w, int h);
static uint8_t* g_base;

// ---------------------------------------------------------------- theme animations
// Only the two ends of the header move (x < ANIM_W and x >= UI_W - ANIM_W, above the link strip), so only
// those small areas are restored, redrawn and uploaded each frame and the menu keeps its 60 fps.
#define ANIM_W 290
#define ANIM_H 98

static const char* const BAT_UP[] = {
    "w.........w",
    "ww..k.k..ww",
    "wwwwkkkwwww",
    ".wwwkkkwww.",
    "..w..k..w..",
};
static const char* const BAT_DOWN[] = {
    "....k.k....",
    "....kkk....",
    "..wwkkkww..",
    ".wwwwkwwww.",
    "ww.......ww",
};
static const char* const PUMPKIN[] = {
    "......gg.......",
    ".....gg........",
    "...ooooooooo...",
    ".ooddooooooddoo",
    "ooddoooooooddoo",
    "oodkkooookkodoo",
    "oodkykoookykdoo",
    "ooddooookoooddo",
    "ooddoooooooodoo",
    "oodykyokyokydoo",
    "ooddkykykykkdoo",
    ".ooddoooooddoo.",
    "...ooooooooo...",
};
static const char* const GHOST_A[] = {
    "...wwwww...",
    "..wwwwwww..",
    ".wwkkwkkww.",
    ".wwkkwkkww.",
    ".wwwwwwwww.",
    ".wwwkkkwww.",
    ".wwwwwwwww.",
    ".wwwwwwwww.",
    ".wwwwwwwww.",
    ".ww.www.ww.",
    ".w...w...w.",
};
static const char* const GHOST_B[] = {
    "...wwwww...",
    "..wwwwwww..",
    ".wwkkwkkww.",
    ".wwkkwkkww.",
    ".wwwwwwwww.",
    ".wwwkkkwww.",
    ".wwwwwwwww.",
    ".wwwwwwwww.",
    ".wwwwwwwww.",
    ".w.www.www.",
    "...w...w...",
};

// What stays still behind the moving parts, drawn with the rest of the header.
static void theme_header_base(void) {
    if (g_theme == UI_THEME_FLASH) {
        // Panels with a timeline on the right, and the path the ball follows on the left.
        rrect(10, 8, ANIM_W - 20, 84, 6, 0x3a3a3a);
        rrect(UI_W - ANIM_W + 10, 8, ANIM_W - 20, 84, 6, 0x3a3a3a);
        rrect(20, 22, 56, 56, 8, RED);
        ftext_c(46, 18, "f", 58, 0xffffff, NO_LINE, 0);
        for (int i = 0; i < 9; i++) {
            float u = (float)i / 8.0f;
            ellipse(98.0f + u * 160.0f, 68.0f - 44.0f * 4.0f * u * (1.0f - u), 2.5f, 2.5f, 0x7a7a7a, 255);
        }
        int tx = UI_W - ANIM_W + 22;
        for (int i = 0; i <= 24; i++) {
            uint32_t c = i % 5 ? 0x4a4a4a : 0x6a6a6a;
            rect(tx + i * 10, 34, 1, 46, c, 255);
        }
        rect(tx, 34, 241, 1, 0x6a6a6a, 255);
        rect(tx, 80, 241, 1, 0x6a6a6a, 255);
        rect(tx, 50, 241, 1, 0x4a4a4a, 255);
        rect(tx, 65, 241, 1, 0x4a4a4a, 255);
        rect(tx + 1, 51, 239, 14, 0x8fa8c8, 255); // a motion tween
        rect(tx + 1, 66, 119, 14, 0xa8d08f, 255);
        ellipse((float)tx + 5, 58, 3, 3, 0x202020, 255);
        ellipse((float)tx + 235, 58, 3, 3, 0x202020, 255);
    } else if (g_theme == UI_THEME_HALLOWEEN) {
        // A night sky with a big moon.
        static const short stars[][2] = { { 22, 14 }, { 96, 8 }, { 170, 28 }, { 250, 12 }, { 60, 62 }, { 214, 70 },
                                          { 1012, 18 }, { 1090, 62 }, { 1150, 10 }, { 1196, 72 }, { 1262, 26 } };
        for (size_t i = 0; i < sizeof(stars) / sizeof(stars[0]); i++) rect(stars[i][0], stars[i][1], 3, 3, 0xf6f0dc, 255);
        for (int r = -36; r <= 36; r += 4) {
            int half = (int)sqrtf((float)(36 * 36 - r * r));
            rect(1090 - (half & ~3), 48 + r, (half & ~3) * 2, 4, 0xf4e9b8, 255);
        }
        rect(1072, 30, 12, 8, 0xd8cc98, 255);
        rect(1100, 56, 16, 8, 0xd8cc98, 255);
        rect(1076, 64, 8, 8, 0xd8cc98, 255);
    }
}

// A little stage in the gap between the footer's texts: original characters acting out Flash-game scenes, a
// different one every few seconds. Small, so it costs no more than the rest of the animations.
#define STAGE_X 826
#define STAGE_Y 662
#define STAGE_W 160
#define STAGE_H 54
#define STAGE_FLOOR (STAGE_Y + 50)

static const char* const BIKE_A[] = {
    ".....hh.....",
    ".....hhs....",
    "....bbb.....",
    "...bbbbb....",
    "....bb.bb...",
    "..rrrrrrrr..",
    ".kkk.rr.kkk.",
    "k...krrk...k",
    "k.w.k..k.w.k",
    ".kkk....kkk.",
};
static const char* const STICK_A[] = {
    "..ss..",
    "..ss..",
    "..bb..",
    ".bbbb.",
    "b.bb.b",
    "..bb..",
    ".k..k.",
    "k....k",
};
static const char* const STICK_B[] = {
    "..ss..",
    "..ss..",
    "..bb..",
    ".bbbb.",
    ".bbbb.",
    "..bb..",
    "..kk..",
    "..kk..",
};
static const char* const CANNON[] = {
    "......kkkk",
    "....kkkkkk",
    "..kkkkkkk.",
    "kkkkkkkk..",
    ".kkkkk....",
    ".rrrrrr...",
    "rkkrrkkr..",
    ".kk..kk...",
};
static const char* const CRITTER[] = {
    "..ggg..",
    ".gwgwg.",
    "ggggggg",
    ".ggggg.",
    "g.g.g.g",
};
static const char* const BALLOON[] = {
    ".rrrr.",
    "rrwrrr",
    "rrrrrr",
    "rrrrrr",
    ".rrrr.",
    "..rr..",
    "..k...",
    "...k..",
};
static const char* const CHEF[] = {
    "..wwww..",
    ".wwwwww.",
    "..wwww..",
    "..ssss..",
    "..ssss..",
    "..wwww..",
    ".wwwwwkk",
    "w.wwww.k",
    "..wwww..",
    "..b..b..",
};
static const char* const BURGER[] = {
    ".yyyy.",
    "gggggg",
    "rrrrrr",
    ".yyyy.",
};
static const char* const WITCH[] = {
    ".....k.......",
    "....kkk......",
    "...kkkkk.....",
    "..kkkkkkk....",
    "....ggg......",
    "....kkkk.....",
    "yyy.kkkkk.bbb",
    "yyybbbbbbbbbb",
    "yyy..kk......",
};
static const char* const SKELETON_A[] = {
    "..www..",
    "..kwk..",
    "..www..",
    "...w...",
    ".wwwww.",
    "w..w..w",
    "...w...",
    "..w.w..",
    ".w...w.",
};
static const char* const SKELETON_B[] = {
    "..www..",
    "..kwk..",
    "..www..",
    "...w...",
    ".wwwww.",
    ".w.w.w.",
    "...w...",
    "..w.w..",
    "..w.w..",
};
static const char* const GRAVE[] = {
    "..pppp..",
    ".pppppp.",
    ".pkpkpp.",
    ".pppppp.",
    ".ppkkpp.",
    ".pppppp.",
    "dddddddd",
};
static const char* const ZOMBIE_HAND[] = {
    "g.g.g",
    "g.g.g",
    "ggggg",
    ".ggg.",
    ".ggg.",
    ".ggg.",
};
static const char* const CAT_A[] = {
    "k...k.....",
    "kk.kk....k",
    "kykyk....k",
    "kkkkk...k.",
    ".kkkkkkkk.",
    ".kkkkkkkk.",
    ".k.k..k.k.",
};
static const char* const CAT_B[] = {
    "k...k.....",
    "kk.kk.....",
    "kykyk...kk",
    "kkkkk...k.",
    ".kkkkkkkk.",
    ".kkkkkkkk.",
    "k.k....k.k",
};

#define ROWS(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void art_on_floor(const char* const* rows, int n, int x, int s) {
    // k black, w white, r red, g green, b blue, y yellow, s skin, h helmet, p stone, d dirt
    const uint32_t pal[10] = { 0x181818, 0xf4f4f4, 0xe0302a, 0x4cc23a, 0x3a78d8, 0xf5c52c, 0xf0c090, 0xe8691a, 0x8a8a98, 0x5a3a20 };
    pixel_art(rows, n, x, STAGE_FLOOR - n * s, s, pal, "kwrgbyshpd");
}

static void art_at(const char* const* rows, int n, int x, int y, int s) {
    pixel_art(rows, n, x, y, s, (const uint32_t[10]){ 0x181818, 0xf4f4f4, 0xe0302a, 0x4cc23a, 0x3a78d8, 0xf5c52c, 0xf0c090, 0xe8691a, 0x8a8a98, 0x5a3a20 }, "kwrgbyshpd");
}

static void stage_scene(float t) {
    const int scene = (int)(t / 7.0f) % 3;
    const float u = fmodf(t, 7.0f) / 7.0f;
    const int step = (int)(t * 8.0f) & 1;
    rect(STAGE_X, STAGE_FLOOR, STAGE_W, 2, darker(YELLOW, 60), 255);
    if (g_theme == UI_THEME_HALLOWEEN) {
        if (scene == 0) { // a witch flies over two graves
            art_on_floor(GRAVE, ROWS(GRAVE), STAGE_X + 14, 3);
            art_on_floor(GRAVE, ROWS(GRAVE), STAGE_X + 120, 3);
            art_at(WITCH, ROWS(WITCH), STAGE_X + (int)(u * 134.0f), STAGE_Y + 2 + (int)(4.0f * sinf(t * 4.0f)), 2);
        } else if (scene == 1) { // a skeleton walks past, chased by a black cat
            int x = STAGE_X + (int)(u * 139.0f);
            art_on_floor(step ? SKELETON_A : SKELETON_B, 9, x, 3);
            if (x - 30 >= STAGE_X) art_on_floor(step ? CAT_A : CAT_B, 7, x - 30, 2);
        } else { // hands come up from the ground
            art_on_floor(GRAVE, ROWS(GRAVE), STAGE_X + 64, 4);
            for (int i = 0; i < 3; i++) {
                float rise = fminf(1.0f, fmaxf(0.0f, u * 3.0f - (float)i * 0.5f));
                int h = (int)(rise * 18.0f);
                if (h > 0) art_at(ZOMBIE_HAND, h / 3 > 6 ? 6 : h / 3, STAGE_X + 10 + i * 62, STAGE_FLOOR - h, 3);
            }
        }
    } else if (g_theme == UI_THEME_FLASH) {
        // Stick figures, as animated on a timeline: walking, then a tweened jump between keyframes.
        if (scene == 2) {
            float j = fmodf(u * 3.0f, 1.0f);
            int x = STAGE_X + 26 + (int)(u * 112.0f);
            for (int i = 2; i >= 0; i--) { // onion skins
                float o = fmaxf(0.0f, j - (float)i * 0.08f);
                art_at(STICK_B, 8, x - i * 12, STAGE_FLOOR - 24 - (int)(22.0f * 4.0f * o * (1.0f - o)), 3);
            }
        } else {
            int dir = scene == 0;
            int x = STAGE_X + 34 + (int)((dir ? u : 1.0f - u) * 106.0f);
            art_on_floor(step ? STICK_A : STICK_B, 8, x, 3);
            art_on_floor(step ? STICK_B : STICK_A, 8, x - 34, 3);
        }
    } else if (scene == 0) { // a stunt bike jumps a ramp
        int x = STAGE_X + (int)(u * 136.0f);
        int ramp = STAGE_X + 40;
        for (int i = 0; i < 30; i += 2) rect(ramp + i, STAGE_FLOOR - i / 2, 2, i / 2, darker(ORANGE, 70), 255);
        float air = (float)(x - (ramp + 20)) / 76.0f;
        int y = air > 0.0f && air < 1.0f ? (int)(30.0f * 4.0f * air * (1.0f - air)) + 14 : air <= 0.0f && air > -0.3f ? (int)((air + 0.3f) / 0.3f * 14.0f) : 0;
        art_at(BIKE_A, ROWS(BIKE_A), x, STAGE_FLOOR - 20 - y, 2);
    } else if (scene == 1) { // a cannon fires a critter at a balloon, which pops
        art_on_floor(CANNON, ROWS(CANNON), STAGE_X + 2, 3);
        float f = fminf(1.0f, u * 2.0f);
        if (u < 0.5f) art_at(BALLOON, ROWS(BALLOON), STAGE_X + 136, STAGE_Y + 2 + (int)(3.0f * sinf(t * 3.0f)), 2);
        else if (u < 0.6f) for (int i = 0; i < 6; i++) rect(STAGE_X + 142 + (i - 3) * (int)((u - 0.5f) * 90.0f), STAGE_Y + 12 + (i % 3 - 1) * (int)((u - 0.5f) * 90.0f), 3, 3, RED, 255);
        art_at(CRITTER, ROWS(CRITTER), STAGE_X + 32 + (int)(f * 108.0f), STAGE_Y + 22 - (int)(28.0f * 4.0f * f * (1.0f - f) * 0.5f), 2);
    } else { // a chef flips a burger
        art_on_floor(CHEF, ROWS(CHEF), STAGE_X + 60, 3);
        float f = fmodf(u * 3.0f, 1.0f);
        art_at(BURGER, ROWS(BURGER), STAGE_X + 88, STAGE_Y + 22 - (int)(26.0f * 4.0f * f * (1.0f - f) * 0.7f), 2);
    }
}

// One of the three moving areas (0 left of the header, 1 right of it, 2 the footer stage). One a frame, in turn:
// uploading all three every frame cost the console 3 ms and took the menu below 60 fps.
static void theme_animate(float t, int part) {
    if (!g_base) return;
    int ax = part == 0 ? 0 : part == 1 ? UI_W - ANIM_W : STAGE_X - 2;
    int ay = part == 2 ? STAGE_Y - 2 : 0;
    int aw = part == 2 ? STAGE_W + 4 : ANIM_W, ah = part == 2 ? STAGE_H + 6 : ANIM_H;
    copy_rect(C, g_base, ax, ay, aw, ah);
    dirty_add(ax, ay, aw, ah);
    if (part == 2) {
        stage_scene(t);
        return;
    }
    if (g_theme == UI_THEME_CLASSIC) {
        // The shapes either side of the title hop in turn.
        const uint32_t cols[4] = { YELLOW, BLUE, PURPLE, GREEN };
        for (int i = 0; i < 4; i++) {
            float hop = 8.0f * sinf(t * 2.5f + (float)i * 0.9f);
            if (part == 0) shape(i, 42.0f + (float)i * 70.0f, 50.0f + hop, 27.0f, cols[i]);
            else shape(i, (float)UI_W - 42.0f - (float)i * 70.0f, 50.0f - hop, 27.0f, cols[i]);
        }
    } else if (g_theme == UI_THEME_FLASH) {
        // The ball tweens along its path, with onion skins behind it; the playhead runs along the timeline.
        if (part == 1) {
            int tx = UI_W - ANIM_W + 22, head = tx + (int)(fmodf(t * 24.0f, 24.0f)) * 10;
            rect(head - 4, 22, 9, 11, RED, 255);
            rect(head, 33, 1, 48, RED, 255);
            return;
        }
        float u = fmodf(t * 0.4f, 2.0f);
        if (u > 1.0f) u = 2.0f - u;
        for (int i = 3; i >= 0; i--) {
            float o = fmaxf(0.0f, u - (float)i * 0.05f);
            float x = 98.0f + o * 160.0f, y = 68.0f - 44.0f * 4.0f * o * (1.0f - o);
            uint32_t c = i == 0 ? RED : darker(RED, 60 - i * 12);
            ellipse(x, y, 13.0f - (float)i, 13.0f - (float)i, c, 255);
        }
    } else {
        if (part == 1) {
            const uint32_t ghost_pal[2] = { 0xf6f0dc, 0x201030 };
            int gx = UI_W - 96, gy = 22 + (int)(9.0f * sinf(t * 1.6f));
            pixel_art((int)(t * 4.0f) % 2 ? GHOST_A : GHOST_B, 11, gx, gy, 5, ghost_pal, "wk");
            return;
        }
        const uint32_t pal[6] = { 0xf26a0f, 0xc24d08, 0x101010, 0xffd23c, 0x5d9e1e, 0xf6f0dc };
        // A jack-o'-lantern with a flickering candle.
        uint32_t lit[6];
        memcpy(lit, pal, sizeof(lit));
        int flick = (int)(t * 12.0f) % 5;
        lit[3] = flick == 0 ? 0xff9a1c : flick == 3 ? 0xfff07a : 0xffd23c;
        pixel_art(PUMPKIN, 13, 14, 26, 5, lit, "odkygw");
        // Bats flap across the two ends; a ghost drifts up and down by the moon.
        const uint32_t bat_pal[2] = { 0x7a58b8, 0xc9a2ff };
        int flap = (int)(t * 8.0f) % 2;
        for (int i = 0; i < 2; i++) {
            float ph = fmodf(t * 0.25f + (float)i * 0.5f, 1.0f);
            int x = 100 + (int)(ph * 150.0f), y = 26 + i * 26 + (int)(8.0f * sinf(t * 3.0f + (float)i));
            pixel_art(flap ^ i ? BAT_UP : BAT_DOWN, 5, x, y, 3, bat_pal, "wk");
        }
    }
}

// ---------------------------------------------------------------- header (drawn once, then copied)

#define HEADER_H 144
static uint8_t* g_header; // UI_W x HEADER_H RGBA
static int g_header_games = -1;

// The name at the top, in each theme's own style (descenders must end above the strip at y 100).
static void draw_logo(void) {
    const int cx = UI_W / 2;
    if (g_theme == UI_THEME_FLASH) {
        // Like the authoring program's title: plain letters, the last word in its red.
        const char* a = "Flashplayer ";
        const char* b = "Emu";
        int x = cx - (ftext_w(a, 76) + ftext_w(b, 76)) / 2;
        ftext(x, -6, a, 76, 0xffffff, NO_LINE, 2);
        ftext(x + ftext_w(a, 76), -6, b, 76, RED, NO_LINE, 2);
    } else if (g_theme == UI_THEME_HALLOWEEN) {
        // Pumpkin letters with slime running down from them.
        static const short drips[][3] = { { 370, 74, 16 }, { 430, 78, 10 }, { 505, 72, 20 }, { 590, 78, 12 },
                                          { 668, 74, 18 }, { 742, 78, 10 }, { 820, 72, 20 }, { 905, 76, 14 } };
        for (size_t i = 0; i < sizeof(drips) / sizeof(drips[0]); i++) {
            rect(drips[i][0], drips[i][1], 8, drips[i][2], GREEN, 255);
            rect(drips[i][0] + 2, drips[i][1] + drips[i][2], 4, 4, GREEN, 255);
        }
        ftext_c(cx, -10, "Flashplayer Emu", 80, ORANGE, 0x1a0a2e, 5);
    } else {
        // Behind the title: a long flat blue oval with a taller green oval in the middle.
        ellipse((float)UI_W / 2 + 4, 54.0f, 350.0f, 30.0f, 0x000000, 140);
        ellipse((float)UI_W / 2, 50.0f, 350.0f, 30.0f, BLUE, 255);
        ellipse((float)UI_W / 2, 49.0f, 330.0f, 10.0f, WHITE, 45); // shine
        ellipse((float)UI_W / 2, 50.0f, 95.0f, 46.0f, GREEN, 255);
        // Red letters, fat yellow outline, dark shadow.
        ftext_c(cx, -10, "Flashplayer Emu", 80, RED, YELLOW, 5);
    }
}

static void draw_header(int ngames) {
    theme_header_base(); // what's behind the side animations (theme_animate)
    draw_logo();

    // Link strip between yellow rules, words in different colours.
    rect(14, 100, UI_W - 28, 3, YELLOW, 255);
    rect(14, 139, UI_W - 28, 3, YELLOW, 255);
    char games[32];
    snprintf(games, sizeof(games), "GAMES (%d)", ngames);
    struct { const char* s; uint32_t c; } items[] = {
        { games, RED }, { ">>>", YELLOW }, { "touch = mouse", g_theme ? LINK_BLUE : BLUE }, { "d-pad = arrows", GREEN },
        { "A = space", WHITE }, { "+ = enter", g_theme ? LINK_BLUE : PURPLE }, { "- = menu", ORANGE },
    };
    int n = (int)(sizeof(items) / sizeof(items[0])), total = 0;
    for (int i = 0; i < n; i++) total += ftext_w(items[i].s, 28);
    int gap = (UI_W - 60 - total) / (n - 1), x = 30;
    for (int i = 0; i < n; i++) {
        ftext(x, 101, items[i].s, 28, items[i].c, NO_LINE, 0);
        x += ftext_w(items[i].s, 28) + gap;
        if (i >= 2 && i < n - 1) rect(x - gap / 2 - 1, 108, 3, 24, YELLOW, 255);
    }
}

static void header(int ngames) {
    if (!g_header) g_header = (uint8_t*)malloc((size_t)UI_W * HEADER_H * 4);
    if (g_header && g_header_games == ngames) {
        memcpy(C, g_header, (size_t)UI_W * HEADER_H * 4);
        return;
    }
    draw_header(ngames);
    if (g_header) {
        memcpy(g_header, C, (size_t)UI_W * HEADER_H * 4);
        g_header_games = ngames;
    }
}

// ---------------------------------------------------------------- picker layout

// Vertical plan (no overlaps): title 0..~96, link strip 100..142, red box 146..614 (heading 146..~199,
// grid 206..606), footer rows from 616 and 662.
#define BOX_X 14
#define BOX_Y 146
#define BOX_W (UI_W - 28)
#define BOX_H 468
#define GRID_X 30
#define GRID_Y 206
#define TILE_W 293
#define TILE_H 200
#define GAP 0
#define GRID_W (TILE_W * UI_COLS)
#define BAR_X (GRID_X + GRID_W + 10) // scroll bar
#define BAR_W 28
#define FOOT_Y 616

#define SET_W 190
#define SET_H 44
#define SET_X (BOX_X + BOX_W - SET_W - 14)
#define SET_Y (BOX_Y + 8)

static int g_top_row;

int ui_settings_button_at(int x, int y) {
    return x >= SET_X - 6 && x < SET_X + SET_W + 6 && y >= SET_Y - 6 && y < SET_Y + SET_H + 6;
}

int ui_tile_at(int n, int x, int y) {
    if (x < GRID_X || y < GRID_Y || x >= GRID_X + GRID_W) return -1;
    int col = (x - GRID_X) / (TILE_W + GAP), row = (y - GRID_Y) / (TILE_H + GAP);
    if (col >= UI_COLS || row >= UI_ROWS) return -1;
    int i = (g_top_row + row) * UI_COLS + col;
    return i < n ? i : -1;
}

int ui_tile_middle_at(int n, int x, int y) {
    int i = ui_tile_at(n, x, y);
    if (i < 0) return -1;
    // The middle half of the picture (y + 12 .. y + 162 in the cell, see tile()).
    int cx = GRID_X + ((x - GRID_X) / TILE_W) * TILE_W + TILE_W / 2;
    int cy = GRID_Y + ((y - GRID_Y) / TILE_H) * TILE_H + 12 + UI_THUMB_H / 2;
    if (x < cx - UI_THUMB_W / 4 || x > cx + UI_THUMB_W / 4 || y < cy - UI_THUMB_H / 4 || y > cy + UI_THUMB_H / 4) return -1;
    return i;
}

int ui_insert_at(int n, int x, int y) {
    if (x < GRID_X - 20 || x >= GRID_X + GRID_W + 20 || y < GRID_Y || y >= GRID_Y + UI_ROWS * TILE_H) return -1;
    if (x < GRID_X) x = GRID_X;
    if (x >= GRID_X + GRID_W) x = GRID_X + GRID_W - 1;
    int col = (x - GRID_X) / TILE_W, row = (y - GRID_Y) / TILE_H;
    int i = (g_top_row + row) * UI_COLS + col;
    if (x - GRID_X - col * TILE_W >= TILE_W / 2) i++; // the right half: after it
    return i > n ? n : i;
}

// Folder pages and dragging (set by main_wiiu.c before drawing).
static char g_folder_name[64];
static int g_in_folder;
static int g_drag_index = -1, g_drag_x, g_drag_y, g_drag_target = -1, g_drag_insert = -1, g_drag_back;

#define BACK_X (BOX_X + 14)
#define BACK_W 150

void ui_set_folder(const char* name) {
    g_in_folder = name != NULL;
    snprintf(g_folder_name, sizeof(g_folder_name), "%s", name ? name : "");
}

int ui_back_button_at(int x, int y) {
    return g_in_folder && x >= BACK_X - 6 && x < BACK_X + BACK_W + 6 && y >= SET_Y - 6 && y < SET_Y + SET_H + 6;
}

void ui_set_drag(int index, int x, int y, int target, int insert, int on_back) {
    g_drag_index = index;
    g_drag_x = x;
    g_drag_y = y;
    g_drag_target = target;
    g_drag_insert = insert;
    g_drag_back = on_back;
}

int ui_top_row(void) {
    return g_top_row;
}

void ui_set_top_row(int row, int n) {
    int rows = (n + UI_COLS - 1) / UI_COLS;
    if (row > rows - UI_ROWS) row = rows - UI_ROWS;
    if (row < 0) row = 0;
    g_top_row = row;
}

static int g_dragging;

int ui_scroll_at(int n, int x, int y, int first) {
    int rows = (n + UI_COLS - 1) / UI_COLS;
    if (rows <= UI_ROWS) return -1;
    int on_bar = x >= BAR_X - 16 && x < BAR_X + BAR_W + 16 && y >= GRID_Y - 10 && y < GRID_Y + UI_ROWS * TILE_H + 10;
    if (first) g_dragging = on_bar;
    if (!g_dragging) return -1;
    float f = (float)(y - GRID_Y) / (float)(UI_ROWS * TILE_H);
    if (f < 0.0f) f = 0.0f;
    if (f > 0.999f) f = 0.999f;
    return (int)(f * (float)rows);
}

static void scroll_bar(int n) {
    int rows = (n + UI_COLS - 1) / UI_COLS;
    if (rows <= UI_ROWS) return;
    int h = UI_ROWS * TILE_H;
    // Track: black with a yellow border, up/down triangles at the ends.
    frame(BAR_X, GRID_Y, BAR_W, h, 3, YELLOW);
    float up[6] = { (float)BAR_X + BAR_W / 2.0f, (float)GRID_Y + 8, (float)BAR_X + 6, (float)GRID_Y + 24,
                    (float)BAR_X + BAR_W - 6, (float)GRID_Y + 24 };
    float dn[6] = { (float)BAR_X + BAR_W / 2.0f, (float)(GRID_Y + h - 8), (float)BAR_X + 6, (float)(GRID_Y + h - 24),
                    (float)BAR_X + BAR_W - 6, (float)(GRID_Y + h - 24) };
    polygon(up, 3, RED, 255);
    polygon(dn, 3, RED, 255);
    // Thumb: how much of the list is on screen, and where.
    int track = h - 60, ty = GRID_Y + 30;
    int th = track * UI_ROWS / rows;
    if (th < 24) th = 24;
    int pos = rows > UI_ROWS ? (track - th) * g_top_row / (rows - UI_ROWS) : 0;
    rect(BAR_X + 5, ty + pos + 2, BAR_W - 10, th, darker(GREEN, 40), 255);
    rect(BAR_X + 5, ty + pos, BAR_W - 10, th, GREEN, 255);
    rect(BAR_X + 8, ty + pos + 4, 4, th - 8, WHITE, 90);
}

// ---------------------------------------------------------------- game info / tiles

void ui_game_info(UiGame* g, const char* sd_root) {
    const char* name = strrchr(g->path, '/');
    name = name ? name + 1 : g->path;
    snprintf(g->title, sizeof(g->title), "%s", name);
    char* dot = strrchr(g->title, '.');
    if (dot && !strcmp(dot, ".swf")) *dot = 0;
    for (char* p = g->title; *p; p++)
        if (*p == '_' || *p == '-') *p = ' ';
    if (g->title[0] >= 'a' && g->title[0] <= 'z') g->title[0] = (char)(g->title[0] - 32);

    char full[400];
    snprintf(full, sizeof(full), "%s%s", sd_root, g->path);
    FILE* f = fopen(full, "rb");
    g->version = 0;
    g->size = 0;
    if (!f) return;
    uint8_t h[8];
    if (fread(h, 1, 8, f) == 8 && (h[0] == 'F' || h[0] == 'C' || h[0] == 'Z') && h[1] == 'W' && h[2] == 'S')
        g->version = h[3];
    fseek(f, 0, SEEK_END);
    g->size = (uint32_t)ftell(f);
    fclose(f);
}

static void fmt_size(uint32_t n, char* out, size_t len) {
    if (n >= 1024 * 1024) snprintf(out, len, "%u.%u MB", n >> 20, (n % (1024 * 1024)) * 10 >> 20);
    else snprintf(out, len, "%u KB", (n + 1023) >> 10);
}

// A game picture (UI_THUMB_W x UI_THUMB_H) scaled into (px, py, w, h).
static void scaled_thumb(const uint8_t* thumb, int px, int py, int w, int h) {
    for (int yy = 0; yy < h; yy++) {
        int dy = py + yy;
        if ((unsigned)dy >= UI_H) continue;
        const uint8_t* row = thumb + (size_t)(yy * UI_THUMB_H / h) * UI_THUMB_W * 4;
        uint8_t* dst = C + (size_t)dy * UI_W * 4;
        for (int xx = 0; xx < w; xx++) {
            int dx = px + xx;
            if ((unsigned)dx < UI_W) memcpy(dst + dx * 4, row + (xx * UI_THUMB_W / w) * 4, 4);
        }
    }
}

// A folder: an orange card with its first four games' pictures in a 2 x 2 grid and how many it holds.
static void folder_picture(const UiGame* g, int px, int py, int iw, int ih) {
    rect(px, py, iw, ih, ORANGE, 255);
    rect(px, py, iw / 3, 8, YELLOW, 255); // the tab
    int gap = 6, cw = (iw - gap * 3) / 2, ch = (ih - 12 - gap * 3) / 2;
    for (int i = 0; i < 4; i++) {
        int cx = px + gap + (i % 2) * (cw + gap), cy = py + 12 + gap + (i / 2) * (ch + gap);
        if (g->sub[i]) scaled_thumb(g->sub[i], cx, cy, cw, ch);
        else rect(cx, cy, cw, ch, darker(ORANGE, 70), 255);
    }
    char n[12];
    snprintf(n, sizeof(n), "%d", g->count);
    int bw = ftext_w(n, 26) + 16;
    ellipse((float)(px + iw - bw / 2 - 2), (float)(py + 14), (float)bw / 2.0f, 15.0f, RED, 255);
    ftext_c(px + iw - bw / 2 - 2, py - 2, n, 26, WHITE, NO_LINE, 2);
}

// The game's picture (zoom 1: copied; otherwise scaled to iw x ih), or a big letter if it has none yet.
static void picture(const UiGame* g, int index, int px, int py, int iw, int ih) {
    if (g->folder) {
        folder_picture(g, px, py, iw, ih);
    } else if (g->thumb && iw == UI_THUMB_W && ih == UI_THUMB_H) {
        for (int yy = 0; yy < UI_THUMB_H; yy++) {
            int dy = py + yy;
            if ((unsigned)dy >= UI_H) continue;
            const uint8_t* src = g->thumb + (size_t)yy * UI_THUMB_W * 4;
            int x0 = px < 0 ? -px : 0, x1 = px + UI_THUMB_W > UI_W ? UI_W - px : UI_THUMB_W;
            if (x1 > x0) memcpy(C + ((size_t)dy * UI_W + px + x0) * 4, src + x0 * 4, (size_t)(x1 - x0) * 4);
        }
    } else if (g->thumb) {
        for (int yy = 0; yy < ih; yy++) {
            int dy = py + yy;
            if ((unsigned)dy >= UI_H) continue;
            const uint8_t* row = g->thumb + (size_t)(yy * UI_THUMB_H / ih) * UI_THUMB_W * 4;
            uint8_t* dst = C + (size_t)dy * UI_W * 4;
            for (int xx = 0; xx < iw; xx++) {
                int dx = px + xx;
                if ((unsigned)dx < UI_W) memcpy(dst + dx * 4, row + (xx * UI_THUMB_W / iw) * 4, 4);
            }
        }
    } else {
        // No picture yet: a big letter on a bright square, like the puzzle pictures on those pages.
        uint32_t c = BRIGHT[(index + 3) % NBRIGHT];
        rect(px, py, iw, ih, c == YELLOW ? BLUE : c, 255);
        char letter[2] = { g->title[0] ? g->title[0] : '?', 0 };
        ftext_c(px + iw / 2, py + ih / 2 - ih * 6 / 10, letter, ih * 9 / 10, YELLOW, 0x000000, 3);
    }
}

// zoom > 1 grows the picture around its center; flash (0..1) washes the cell white (the launch animation).
static void tile(const UiGame* g, int index, int x, int y, int selected, float t, float zoom, float flash) {
    // Cell plan: green selection frame y+2..y+6, picture y+12..y+162 (its border from y+9 to y+165),
    // name y+162 (letters ~y+171..y+197), underline y+192, cell divider from y+198.
    int iw = (int)(UI_THUMB_W * zoom), ih = (int)(UI_THUMB_H * zoom);
    int px = x + (TILE_W - iw) / 2, py = y + 12 - (ih - UI_THUMB_H) / 2;
    if (selected) {
        // A pulsing green box, like the highlighted section boxes.
        int glow = (int)(150.0f + 105.0f * (0.5f + 0.5f * sinf(t * 6.0f)));
        rect(x + 6, y + 6, TILE_W - 12, TILE_H - 12, T->sel, 255);
        frame(x + 2, y + 2, TILE_W - 4, TILE_H - 4, 4, GREEN);
        rect(x + 2, y + 2, TILE_W - 4, 4, WHITE, 255 - glow);
    }
    rect(px - 3, py - 3, iw + 6, ih + 6, selected ? YELLOW : PAGE_BG, 255);
    picture(g, index, px, py, iw, ih);
    // The name as a blue underlined link (yellow when selected).
    uint32_t c = selected ? YELLOW : LINK_BLUE;
    int max_w = TILE_W - 20, ny = y + 162;
    ftext_fit(x + TILE_W / 2, ny, g->title, 28, c, NO_LINE, 2, max_w, 1);
    int w = ftext_w(g->title, 28);
    if (w > max_w) w = max_w;
    rect(x + (TILE_W - w) / 2, ny + 30, w, 2, c, 255);
    if (flash > 0.0f) rect(x, y, TILE_W, TILE_H, WHITE, (int)(flash * 220.0f));
}

// Yellow lines between the cells, like a table of puzzles.
static void grid_lines(void) {
    frame(GRID_X - 4, GRID_Y - 4, GRID_W + 8, UI_ROWS * TILE_H + 8, 4, YELLOW);
    for (int c = 1; c < UI_COLS; c++) rect(GRID_X + c * TILE_W - 2, GRID_Y, 4, UI_ROWS * TILE_H, YELLOW, 255);
    for (int r = 1; r < UI_ROWS; r++) rect(GRID_X, GRID_Y + r * TILE_H - 2, GRID_W, 4, YELLOW, 255);
}


// ---- changed areas
// The console's CPU is slow at copying whole 1280x720 pictures (the menu ran well under 60 fps copying
// the cached base, then uploading it all, every frame). While the picker or a settings page stays up,
// only the areas that change are restored from the cached picture, redrawn and uploaded.
// Kinds of the last frame drawn into the canvas (a new kind means everything changed).
enum { KIND_OTHER, KIND_PICKER, KIND_SETTINGS, KIND_CREDITS };
static int g_kind = KIND_OTHER;
static uint32_t g_kind_key;
static const uint8_t* g_kind_canvas;
static int g_dirty[32][4], g_ndirty, g_dirty_all = 1;
static int g_prev[12][4], g_nprev; // what was drawn over the cached picture last frame

static void dirty_add(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > UI_W) w = UI_W - x;
    if (y + h > UI_H) h = UI_H - y;
    if (w <= 0 || h <= 0) return;
    for (int i = 0; i < g_ndirty; i++) // (an area restored and redrawn is uploaded once)
        if (g_dirty[i][0] == x && g_dirty[i][1] == y && g_dirty[i][2] == w && g_dirty[i][3] == h) return;
    if (g_ndirty == 32) { g_dirty_all = 1; return; }
    int* d = g_dirty[g_ndirty++];
    d[0] = x; d[1] = y; d[2] = w; d[3] = h;
}

// Starts a frame of `kind`: 1 if the canvas still holds the last frame of the same kind and key (only
// changed areas need drawing), 0 if everything must be drawn.
static int frame_begin(int kind, uint32_t key) {
    int same = kind != KIND_OTHER && g_kind == kind && g_kind_key == key && g_kind_canvas == C;
    g_kind = kind;
    g_kind_key = key;
    g_kind_canvas = C;
    g_ndirty = 0;
    g_dirty_all = !same;
    if (!same) g_nprev = 0;
    return same;
}

// Puts back the areas drawn over the cached picture last frame (they are uploaded again too).
static void restore_prev(const uint8_t* from) {
    for (int i = 0; i < g_nprev; i++) {
        int* r = g_prev[i];
        for (int y = r[1]; y < r[1] + r[3]; y++)
            memcpy(C + ((size_t)y * UI_W + r[0]) * 4, from + ((size_t)y * UI_W + r[0]) * 4, (size_t)r[2] * 4);
        dirty_add(r[0], r[1], r[2], r[3]);
    }
    g_nprev = 0;
}

// An area drawn over the cached picture this frame.
static void drawn_over(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > UI_W) w = UI_W - x;
    if (y + h > UI_H) h = UI_H - y;
    if (w <= 0 || h <= 0 || g_nprev == 12) return;
    int* r = g_prev[g_nprev++];
    r[0] = x; r[1] = y; r[2] = w; r[3] = h;
    dirty_add(x, y, w, h);
}

void ui_forget_screen(void) {
    g_kind = KIND_OTHER;
}

int ui_take_dirty(int (*rects)[4], int max) {
    int n;
    if (g_dirty_all || g_ndirty > max) {
        rects[0][0] = rects[0][1] = 0;
        rects[0][2] = UI_W;
        rects[0][3] = UI_H;
        n = 1;
    } else {
        for (int i = 0; i < g_ndirty; i++) memcpy(rects[i], g_dirty[i], sizeof(rects[i]));
        n = g_ndirty;
    }
    g_dirty_all = 1;
    g_ndirty = 0;
    return n;
}

// Everything on the picker that only changes with the scroll position or the game list (page, header,
// red box, heading, settings oval, grid with every visible game, scroll bar, footer captions). Drawn
// once into g_base and copied each frame; only the selection, the info line and the equalizer are drawn
// per frame. (Redrawing it all every frame took ~23 ms of CPU, too much for 60 fps.)
static uint8_t* g_base;
static uint32_t g_base_key;

static uint32_t key_str(uint32_t k, const char* s) {
    while (*s) k = (k ^ (uint8_t)*s++) * 16777619u;
    return k * 16777619u;
}

static uint32_t base_key(const UiGame* games, int n) {
    uint32_t k = 2166136261u;
    uint32_t parts[4] = { (uint32_t)n, (uint32_t)(uintptr_t)games, (uint32_t)g_drag_index, (uint32_t)g_in_folder };
    for (int i = 0; i < 4; i++) k = (k ^ parts[i]) * 16777619u;
    k = key_str(k, g_folder_name);
    for (int i = 0; i < n; i++) {
        // Each tile: its picture (or, for a folder, its pictures, count and name) and its game.
        k = (k ^ (uint32_t)(uintptr_t)games[i].thumb) * 16777619u;
        k = key_str(k, games[i].path);
        if (games[i].folder) {
            k = key_str(k, games[i].title);
            k = (k ^ (uint32_t)games[i].count) * 16777619u;
            for (int s = 0; s < 4; s++) k = (k ^ (uint32_t)(uintptr_t)games[i].sub[s]) * 16777619u;
        }
    }
    return k | 1; // never 0 (0 = nothing cached)
}

// The grid's lines, the tiles on screen and the scroll bar.
static void draw_grid(const UiGame* games, int n) {
    grid_lines();
    for (int r = 0; r < UI_ROWS; r++)
        for (int col = 0; col < UI_COLS; col++) {
            int i = (g_top_row + r) * UI_COLS + col;
            if (i >= n) break;
            if (i == g_drag_index) continue; // picked up: its place stays empty
            tile(&games[i], i, GRID_X + col * (TILE_W + GAP), GRID_Y + r * (TILE_H + GAP), 0, 0.0f, 1.0f, 0.0f);
        }
    scroll_bar(n);
}

static void draw_base(const UiGame* games, int n) {
    background();
    header(n);
    frame(BOX_X, BOX_Y, BOX_W, BOX_H, 5, RED);
    if (g_in_folder) {
        // A folder's page: its name, a back button (B) and a rename button (X).
        arrow_heading(GRID_X + GRID_W / 2, BOX_Y, g_folder_name, 42);
        oval_button(BACK_X, SET_Y, BACK_W, SET_H, BLUE, "< back", 30, 0);
        oval_button(SET_X, SET_Y, SET_W, SET_H, PURPLE, "rename", 30, 0);
    } else {
        arrow_heading(GRID_X + GRID_W / 2, BOX_Y, "Pick a game!", 42);
        oval_button(SET_X, SET_Y, SET_W, SET_H, PURPLE, "settings", 30, 0);
    }
    if (!n) {
        ftext_c(UI_W / 2, GRID_Y + 40, "No games yet!", 70, RED, YELLOW, 4);
        ftext_c(UI_W / 2, GRID_Y + 160, "Put .swf files in sd:/wiiu/apps/flashplayeremu/swf/", 34, WHITE, NO_LINE, 2);
        ftext_c(UI_W / 2, GRID_Y + 210, "(a game with XML or other files: give it its own folder in there)", 28, GREEN, NO_LINE, 2);
    } else {
        draw_grid(games, n);
    }
    const char* keys = g_in_folder ? "A = play   B = back   X = rename" : "A = play   L/R = page   + = settings";
    ftext(UI_W - 24 - ftext_w(keys, 30), FOOT_Y, keys, 30, YELLOW, NO_LINE, 2);
    ftext(90, FOOT_Y + 44, "Now playing:", 30, WHITE, NO_LINE, 2);
    const char* song = g_theme == UI_THEME_FLASH ? "\"Sneaky Snitch\" by Kevin MacLeod"
                       : g_theme == UI_THEME_HALLOWEEN ? "\"Not As It Seems\" by Kevin MacLeod"
                                                       : "\"Cipher\" by Kevin MacLeod";
    ftext_fit(90 + ftext_w("Now playing: ", 30), FOOT_Y + 44, song, 30, GREEN, NO_LINE, 2, 620, 0);
    // "Port by Charliebear31", the name in bright letters
    const char* by = "Port by ";
    const char* name = "Charliebear31";
    int x = UI_W - 24 - ftext_w(by, 30) - ftext_w(name, 30);
    ftext(x, FOOT_Y + 44, by, 30, WHITE, NO_LINE, 2);
    x += ftext_w(by, 30);
    for (int i = 0; name[i]; i++) {
        char ch[2] = { name[i], 0 };
        ftext(x, FOOT_Y + 44, ch, 30, BRIGHT[(i + 1) % NBRIGHT] == YELLOW ? ORANGE : BRIGHT[(i + 1) % NBRIGHT], NO_LINE, 2);
        x += ftext_w(ch, 30);
    }
}

// The chosen tile and its info line stay on the canvas until the choice changes; only the glow on its top
// edge and the equalizer change each frame. (Redrawing the tile every frame took most of the menu's time.)
static int g_sel_drawn = -1;
static int g_sel_rects[2][4], g_nsel_rects;
static uint32_t g_base_nokey; // the picture's key without the scroll position

static void copy_rect(uint8_t* to, const uint8_t* from, int x, int y, int w, int h);

static void restore_sel(void) {
    for (int i = 0; i < g_nsel_rects; i++) {
        int* r = g_sel_rects[i];
        copy_rect(C, g_base, r[0], r[1], r[2], r[3]);
        dirty_add(r[0], r[1], r[2], r[3]);
    }
    g_nsel_rects = 0;
    g_sel_drawn = -1;
}

static void sel_rect(int x, int y, int w, int h) {
    int* r = g_sel_rects[g_nsel_rects++];
    r[0] = x; r[1] = y; r[2] = w; r[3] = h;
    dirty_add(x, y, w, h);
}

// The chosen tile's details, bottom left.
static void info_line(const UiGame* g) {
    char info[96], size[24];
    fmt_size(g->size, size, sizeof(size));
    if (g->folder)
        snprintf(info, sizeof(info), "%s  (folder, %d game%s)", g->title, g->count, g->count == 1 ? "" : "s");
    else if (g->version) snprintf(info, sizeof(info), "%s  (SWF %d, %s)", g->title, g->version, size);
    else snprintf(info, sizeof(info), "%s  (%s)", g->title, size);
    ftext_fit(24, FOOT_Y, info, 30, WHITE, NO_LINE, 2, 600, 0);
}

void ui_draw_picker(uint8_t* canvas, const UiGame* games, int n, int sel, float t, float level, float launch) {
    C = canvas;
    if (n && g_drag_index < 0) { // (while dragging, the grid scrolls by itself: ui_set_top_row)
        int row = sel / UI_COLS;
        if (row < g_top_row) g_top_row = row;
        if (row >= g_top_row + UI_ROWS) g_top_row = row - UI_ROWS + 1;
    }
    uint32_t nokey = base_key(games, n);
    uint32_t key = ((nokey ^ (uint32_t)g_top_row) * 16777619u) | 1;
    if (!g_base) g_base = (uint8_t*)malloc((size_t)UI_W * UI_H * 4);
    int picker_up = g_kind == KIND_PICKER && g_kind_canvas == C;
    if (g_base && g_base_key == key && frame_begin(KIND_PICKER, key)) {
        restore_prev(g_base); // only last frame's equalizer (and dragged tile)
        if (g_drag_index >= 0 || launch > 0.0f || g_sel_drawn != sel) restore_sel();
    } else if (g_base && g_base_key && picker_up && g_base_nokey == nokey) {
        // Only scrolled: just the grid is drawn again and uploaded, not the whole screen.
        restore_prev(g_base);
        restore_sel();
        int saved[32][4], nsaved = g_ndirty;
        memcpy(saved, g_dirty, sizeof(saved));
        int gx = GRID_X - 4, gy = GRID_Y - 4, gw = BAR_X + BAR_W + 2 - gx, gh = UI_ROWS * TILE_H + 8;
        rect(gx, gy, gw, gh, PAGE_BG, 255);
        draw_grid(games, n);
        copy_rect(g_base, C, gx, gy, gw, gh);
        g_base_key = key;
        frame_begin(KIND_PICKER, key);
        g_dirty_all = 0;
        for (int i = 0; i < nsaved; i++) dirty_add(saved[i][0], saved[i][1], saved[i][2], saved[i][3]);
        dirty_add(gx, gy, gw, gh);
    } else if (g_base && g_base_key == key) {
        memcpy(C, g_base, (size_t)UI_W * UI_H * 4);
        g_sel_drawn = -1;
        g_nsel_rects = 0;
    } else {
        frame_begin(KIND_OTHER, 0);
        draw_base(games, n);
        g_sel_drawn = -1;
        g_nsel_rects = 0;
        if (g_base) {
            memcpy(g_base, C, (size_t)UI_W * UI_H * 4);
            g_base_key = key;
            g_base_nokey = nokey;
            frame_begin(KIND_PICKER, key); // from here on the canvas holds the cached picture
            g_dirty_all = 1;
        }
    }

    if (n && g_drag_index >= 0 && g_drag_index < n) {
        // Dragging: where it would land (a red bar between tiles, or a highlighted tile to make a folder
        // with), and the tile itself under the finger.
        if (g_drag_target >= 0) {
            int r = g_drag_target / UI_COLS - g_top_row, c = g_drag_target % UI_COLS;
            if (r >= 0 && r < UI_ROWS) {
                int x = GRID_X + c * TILE_W, y = GRID_Y + r * TILE_H;
                frame(x + 2, y + 2, TILE_W - 4, TILE_H - 4, 6, GREEN);
                const char* what = games[g_drag_target].folder ? "add to folder" : "make a folder";
                ftext_c(x + TILE_W / 2, y + 125, what, 30, YELLOW, 0x000000, 2);
                drawn_over(x, y, TILE_W, TILE_H);
            }
        } else if (g_drag_insert >= 0) {
            int slot = g_drag_insert, r = slot / UI_COLS - g_top_row, c = slot % UI_COLS;
            if (c == 0 && slot > 0 && r > 0 && (r - 1) < UI_ROWS && slot == n) { // after the last tile of a row
                r--;
                c = UI_COLS;
            }
            if (r >= 0 && r < UI_ROWS) {
                int x = GRID_X + c * TILE_W - 5, y = GRID_Y + r * TILE_H + 6;
                rect(x, y, 10, TILE_H - 12, RED, 255);
                rect(x + 3, y + 3, 4, TILE_H - 18, YELLOW, 255);
                drawn_over(x, y, 10, TILE_H - 12);
            }
        }
        if (g_drag_back) {
            oval_button(BACK_X, SET_Y, BACK_W, SET_H, GREEN, "< back", 30, 1);
            drawn_over(BACK_X - 8, SET_Y - 8, BACK_W + 16, SET_H + 16);
        }
        // The picture only, small, up and to the left of the finger: what's under the finger (the red
        // bar, the highlighted tile) stays in view.
        const UiGame* d = &games[g_drag_index];
        int iw = UI_THUMB_W * 7 / 10, ih = UI_THUMB_H * 7 / 10;
        int x = g_drag_x - iw - 14, y = g_drag_y - ih - 14;
        rect(x - 5, y - 5, iw + 10, ih + 10, YELLOW, 255);
        picture(d, g_drag_index, x, y, iw, ih);
        ftext_fit(x + iw / 2, y + ih + 4, d->title, 24, YELLOW, 0x000000, 2, iw + 60, 1);
        drawn_over(x - 50, y - 10, iw + 100, ih + 50);
    } else if (n) {
        // The highlight jumps straight to the chosen tile (it used to slide there, carrying the old picture).
        int sx = GRID_X + (sel % UI_COLS) * (TILE_W + GAP);
        int sy = GRID_Y + (sel / UI_COLS - g_top_row) * (TILE_H + GAP);
        if (launch > 0.0f) {
            // Launch: the chosen picture pops up (fast ease-out over the first third) and flashes white.
            float pop = fminf(launch * 3.0f, 1.0f);
            float zoom = 1.0f + 0.12f * (1.0f - (1.0f - pop) * (1.0f - pop));
            float flash = fmaxf(0.0f, 1.0f - launch * 4.0f);
            tile(&games[sel], sel, sx, sy, 1, t, zoom, flash);
            drawn_over(sx - 40, sy - 30, TILE_W + 80, TILE_H + 60); // with room for its zoom
            info_line(&games[sel]);
            drawn_over(0, FOOT_Y - 10, 640, 54);
        } else {
            if (g_sel_drawn != sel) {
                tile(&games[sel], sel, sx, sy, 1, t, 1.0f, 0.0f);
                sel_rect(sx, sy, TILE_W, TILE_H);
                info_line(&games[sel]);
                sel_rect(0, FOOT_Y - 10, 640, 54);
                g_sel_drawn = sel;
            }
            // The pulsing top edge: green to white, drawn opaque so it needs nothing restored under it.
            int w = (int)(127.5f * (0.5f + 0.5f * sinf(t * 6.0f)));
            uint32_t edge = (uint32_t)(((GREEN >> 16 & 255) * (255 - w) + 255 * w) / 255) << 16 |
                            (uint32_t)(((GREEN >> 8 & 255) * (255 - w) + 255 * w) / 255) << 8 |
                            (uint32_t)(((GREEN & 255) * (255 - w) + 255 * w) / 255);
            rect(sx + 2, sy + 2, TILE_W - 4, 4, edge, 255);
            dirty_add(sx + 2, sy + 2, TILE_W - 4, 4);
        }
    }
    {
        static int part;
        if (g_dirty_all) {
            for (int i = 0; i < 3; i++) theme_animate(t, i);
        } else {
            theme_animate(t, part);
            part = (part + 1) % 3;
        }
    }
    // equalizer bars
    for (int i = 0; i < 6; i++) {
        float hgt = 4.0f + level * 30.0f * (0.55f + 0.45f * sinf(t * (6.0f + (float)i * 1.7f) + (float)i));
        rect(24 + i * 9, UI_H - 14 - (int)hgt, 6, (int)hgt, BRIGHT[i], 255);
    }
    drawn_over(20, UI_H - 54, 60, 44);
}

// ---------------------------------------------------------------- loading screen, borders

void ui_draw_progress(uint8_t* canvas, int done, int total, const char* name, float t) {
    C = canvas;
    frame_begin(KIND_OTHER, 0);
    background();
    // A row of hopping shapes so the screen visibly keeps going.
    const uint32_t hop[4] = { YELLOW, BLUE, PURPLE, GREEN };
    for (int i = 0; i < 8; i++) {
        float bounce = fabsf(sinf(t * 4.0f + (float)i * 0.6f)) * 22.0f;
        shape(i % 4, (float)UI_W / 2 - 245.0f + (float)i * 70.0f, (float)BOX_Y + 430.0f - bounce, 18.0f, hop[i % 4]);
    }
    header(total);
    frame(BOX_X, BOX_Y, BOX_W, BOX_H, 5, RED);
    arrow_heading(UI_W / 2, BOX_Y + 40, "Taking game pictures", 54);
    ftext_fit(UI_W / 2, BOX_Y + 140, name, 50, LINK_BLUE, NO_LINE, 3, BOX_W - 80, 1);
    char count[64];
    snprintf(count, sizeof(count), "%d of %d  (only the first time a game is added)", done + 1, total);
    ftext_c(UI_W / 2, BOX_Y + 210, count, 32, GREEN, NO_LINE, 2);
    int bx = 120, bw = UI_W - 240, by = BOX_Y + 300;
    frame(bx, by, bw, 50, 5, YELLOW);
    int fw = total ? (bw - 20) * done / total : 0;
    for (int i = 0; i < NBRIGHT; i++) {
        int x0 = bx + 10 + (bw - 20) * i / NBRIGHT, x1 = bx + 10 + (bw - 20) * (i + 1) / NBRIGHT;
        if (x0 >= bx + 10 + fw) break;
        if (x1 > bx + 10 + fw) x1 = bx + 10 + fw;
        rect(x0, by + 10, x1 - x0, 30, BRIGHT[i], 255);
    }
}

void ui_draw_loading(uint8_t* canvas, const char* name) {
    C = canvas;
    frame_begin(KIND_OTHER, 0);
    background();
    ftext_c(UI_W / 2, UI_H / 2 - 100, "Loading...", 80, RED, YELLOW, 4);
    ftext_fit(UI_W / 2, UI_H / 2 + 20, name, 44, LINK_BLUE, NO_LINE, 3, UI_W - 120, 1);
}

void ui_draw_border(uint8_t* canvas, int sx, int sy, int sw, int sh) {
    C = canvas;
    frame_begin(KIND_OTHER, 0);
    background();
    // Thick red frame around the game.
    int f = 6;
    rect(sx - f, sy, f, sh, RED, 255);
    rect(sx + sw, sy, f, sh, RED, 255);
    int bar = sx - f; // width of each side bar
    if (bar < 8) return;

    // Left: shapes, then the title stacked letter by letter.
    const uint32_t cols[4] = { YELLOW, BLUE, PURPLE, GREEN };
    float r = bar >= 150 ? 22.0f : (float)bar * 0.15f;
    for (int i = 0; i < 4; i++)
        shape(i, (float)bar / 2 + (i % 2 ? r * 1.3f : -r * 1.3f), 34.0f + (float)(i / 2) * r * 2.7f, r, cols[i]);
    const char* words[] = { "FLASH", "EMU" };
    // Capitals with their outline are about 0.8 px tall; a step of 0.85 px keeps them apart, and the
    // whole column (8 letters) must fit under the shapes in 720 lines.
    int top = (int)(34.0f + r * 4.0f);
    int px = (UI_H - top - 30) * 100 / (8 * 85 + 40);
    if (px > 64) px = 64;
    if (px > bar * 8 / 10) px = bar * 8 / 10;
    int y = top - px * 25 / 100; // the letter cell starts above the capital
    for (int w = 0; w < 2; w++) {
        for (const char* p = words[w]; *p; p++) {
            char ch[2] = { *p, 0 };
            // In the same style as the name on the menu.
            if (g_theme == UI_THEME_FLASH) ftext_c(bar / 2, y, ch, px, w ? RED : 0xffffff, NO_LINE, 2);
            else if (g_theme == UI_THEME_HALLOWEEN) ftext_c(bar / 2, y, ch, px, ORANGE, 0x1a0a2e, 3);
            else ftext_c(bar / 2, y, ch, px, RED, YELLOW, 3);
            y += px * 85 / 100;
        }
        y += px * 40 / 100;
    }

    // Right: the controls, a card for each, with a picture of the button, as big as the bar allows.
    int m = bar >= 120 ? 10 : 3;
    int rx = sx + sw + f + m, pw = UI_W - rx - m;
    if (pw < 16) return;
    float k = pw >= 120 ? 1.0f : (float)pw / 120.0f; // of the full-size pictures
    const uint32_t accent[6] = { BLUE, RED, PURPLE, GREEN, ORANGE, YELLOW };
    const char* what[6] = { "mouse", "clicks", "arrows", "space", "enter", "menu" };
    int ch = 108, cy = 16;
    int lpx = (int)(30.0f * k);
    int cr = pw / 4 < 14 ? pw / 4 : 14;
    for (int i = 0; i < 6; i++) {
        uint32_t c = accent[i];
        rrect(rx + 3, cy + 4, pw, ch, cr, 0x000000);
        rrect(rx, cy, pw, ch, cr, c);
        rrect(rx + 3, cy + 3, pw - 6, ch - 6, cr > 3 ? cr - 3 : 0, darker(c, 30));
        float bx = (float)rx + (float)pw / 2, by = (float)cy + 40.0f;
        switch (i) {
        case 0: // left stick
            ellipse(bx, by, 25 * k, 25 * k, 0x101010, 255);
            ellipse(bx, by, 22 * k, 22 * k, 0x505050, 255);
            ellipse(bx, by, 15 * k, 15 * k, 0xd8d8d8, 255);
            break;
        case 1: { // L and R
            int bw = (int)(44.0f * k), bh = (int)(36.0f * k), gap = (int)(3.0f * k) + 1;
            int br = (int)(9.0f * k), fpx = (int)(32.0f * k);
            rrect((int)bx - bw - gap, (int)by - bh / 2, bw, bh, br, 0xe8e8e8);
            rrect((int)bx + gap, (int)by - bh / 2, bw, bh, br, 0xe8e8e8);
            ftext_c((int)bx - bw / 2 - gap, (int)by - fpx * 11 / 16, "L", fpx, 0x202020, NO_LINE, 0);
            ftext_c((int)bx + bw / 2 + gap, (int)by - fpx * 11 / 16, "R", fpx, 0x202020, NO_LINE, 0);
            break;
        }
        case 2: { // d-pad
            int a = (int)(26.0f * k), b = (int)(9.0f * k);
            rrect((int)bx - b, (int)by - a, b * 2, a * 2, (int)(4.0f * k), 0xe8e8e8);
            rrect((int)bx - a, (int)by - b, a * 2, b * 2, (int)(4.0f * k), 0xe8e8e8);
            ellipse(bx, by, 5 * k, 5 * k, 0x707070, 255);
            break;
        }
        default: { // a round button
            const char* face = i == 3 ? "A" : i == 4 ? "+" : "-";
            int fpx = (int)(38.0f * k);
            ellipse(bx, by, 25 * k, 25 * k, 0xe8e8e8, 255);
            ftext_c((int)bx, (int)by - fpx * 2 / 3, face, fpx, 0x202020, NO_LINE, 0);
            break;
        }
        }
        if (lpx >= 9) ftext_c((int)bx, cy + 68 + (30 - lpx) / 2, what[i], lpx, 0xffffff, NO_LINE, lpx >= 20 ? 1 : 0);
        cy += ch + 8;
    }
}
// ---------------------------------------------------------------- settings / credits panels

// The menu behind the settings and credits pages, darkened: made once per menu picture (g_base), not
// each time a page changes (darkening the whole screen was slow on the console).
static uint8_t* g_dim;
static uint32_t g_dim_key;

// Puts the darkened menu on the canvas; 0 if there's no menu picture yet.
static int dim_background(void) {
    if (!g_base) return 0;
    if (!g_dim) g_dim = (uint8_t*)malloc((size_t)UI_W * UI_H * 4);
    if (g_dim && g_dim_key == g_base_key) {
        memcpy(C, g_dim, (size_t)UI_W * UI_H * 4);
        return 1;
    }
    memcpy(C, g_base, (size_t)UI_W * UI_H * 4);
    dim_all();
    if (g_dim) {
        memcpy(g_dim, C, (size_t)UI_W * UI_H * 4);
        g_dim_key = g_base_key;
    }
    return 1;
}

// Copies rows of the rect (x, y, w, h) from one canvas-sized picture to another.
static void copy_rect(uint8_t* to, const uint8_t* from, int x, int y, int w, int h) {
    for (int r = y; r < y + h; r++)
        memcpy(to + ((size_t)r * UI_W + x) * 4, from + ((size_t)r * UI_W + x) * 4, (size_t)w * 4);
}

// A black panel inside a thick red border, and an arrow heading (over the darkened menu).
static void panel(int x, int y, int w, int h, const char* title) {
    rect(x, y, w, h, PAGE_BG, 255);
    frame(x, y, w, h, 6, RED);
    frame(x + 10, y + 10, w - 20, h - 20, 3, YELLOW);
    arrow_heading(x + w / 2, y + 16, title, 50);
}

#define SP_X 200
#define SP_Y 40
#define SP_W 880
#define SP_ROW_Y (SP_Y + 100)
#define SP_ROW_H 66

int ui_settings_row_at(int n, int x, int y) {
    if (x < SP_X + 30 || x >= SP_X + SP_W - 30 || y < SP_ROW_Y) return -1;
    int r = (y - SP_ROW_Y) / SP_ROW_H;
    return r < n ? r : -1;
}

// The settings and credits pages are drawn once into g_over and copied while nothing on them changes
// (dimming the whole screen and drawing the panel every frame made the menu stutter); only the glow on
// the chosen row is drawn each frame. The menu behind stays as it was when the page was drawn.
static uint8_t* g_over;
static uint32_t g_over_key;
static void draw_settings_page(const char* const* labels, const char* const* values, int n, int sel);

static uint32_t hash_str(uint32_t h, const char* s) {
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h * 16777619u;
}

// 1 = the cached page was copied to the canvas; 0 = draw it, then call over_save(key).
static int over_load(uint32_t key, int kind) {
    if (!g_over) g_over = (uint8_t*)malloc((size_t)UI_W * UI_H * 4);
    if (!g_over || g_over_key != key) return 0;
    memcpy(C, g_over, (size_t)UI_W * UI_H * 4);
    frame_begin(kind, key); // the canvas now holds the cached page
    g_dirty_all = 1;
    return 1;
}

static void over_save(uint32_t key) {
    if (!g_over) return;
    memcpy(g_over, C, (size_t)UI_W * UI_H * 4);
    g_over_key = key;
}

// Each settings row's finished picture, plain and chosen, so moving between rows is a copy.
#define ROW_BYTES ((size_t)(SP_W - 60) * SP_ROW_H * 4)
static uint8_t* g_row_px[UI_SETTINGS_MAX][2];
static uint32_t g_row_key[UI_SETTINGS_MAX][2];
static uint32_t g_row_shown[UI_SETTINGS_MAX]; // what each row on the page looks like now
static int g_rows_on_page;

static void draw_row(const char* const* labels, const char* const* values, int i, int sel) {
    const uint32_t rows[] = { BLUE, PURPLE, RED, GREEN, ORANGE };
    int y = SP_ROW_Y + i * SP_ROW_H;
    uint32_t c = rows[i % 5];
    rect(SP_X + 30, y - 6, SP_W - 60, SP_ROW_H, PAGE_BG, 255);
    if (i == sel) frame(SP_X + 30, y - 4, SP_W - 60, SP_ROW_H - 4, 4, GREEN);
    slant_button(SP_X + 44, y + 2, SP_W - 88, SP_ROW_H - 16, i == sel ? c : darker(c, 70), i % 2);
    ftext(SP_X + 70, y - 2, labels[i], 38, YELLOW, 0x000000, 0);
    if (values[i][0]) {
        char v[48];
        snprintf(v, sizeof(v), "< %s >", values[i]);
        ftext(SP_X + SP_W - 70 - ftext_w(v, 38), y - 2, v, 38, WHITE, 0x000000, 0);
    }
}

// Puts row i on the canvas if it looks different now; 1 if it did.
static int row_paint(const char* const* labels, const char* const* values, int i, int sel) {
    int st = i == sel, x = SP_X + 30, y = SP_ROW_Y + i * SP_ROW_H - 6, w = SP_W - 60;
    uint32_t key = (hash_str(hash_str(2166136261u, labels[i]), values[i]) << 1) | (uint32_t)st | 0x80000000u;
    if (g_row_shown[i] == key) return 0;
    g_row_shown[i] = key;
    if (!g_row_px[i][st]) g_row_px[i][st] = (uint8_t*)malloc(ROW_BYTES);
    uint8_t* px = g_row_px[i][st];
    if (px && g_row_key[i][st] == key) {
        for (int r = 0; r < SP_ROW_H; r++)
            memcpy(C + ((size_t)(y + r) * UI_W + x) * 4, px + (size_t)r * w * 4, (size_t)w * 4);
        return 1;
    }
    draw_row(labels, values, i, sel);
    if (px) {
        for (int r = 0; r < SP_ROW_H; r++)
            memcpy(px + (size_t)r * w * 4, C + ((size_t)(y + r) * UI_W + x) * 4, (size_t)w * 4);
        g_row_key[i][st] = key;
    }
    return 1;
}

void ui_draw_settings(uint8_t* canvas, const char* const* labels, const char* const* values, int n, int sel, float t) {
    C = canvas;
    uint32_t key = g_base_key * 31u + 1u + (uint32_t)n * 7u + (uint32_t)sel * 131u;
    for (int i = 0; i < n; i++) key = hash_str(hash_str(key, labels[i]), values[i]);
    if (!key) key = 1;
    int showing_page = g_kind == KIND_SETTINGS && g_kind_canvas == C && g_over && g_rows_on_page == n;
    if (g_over && g_over_key == key && frame_begin(KIND_SETTINGS, key)) {
        restore_prev(g_over); // just the glow strip
    } else if (showing_page && g_over_key != key) {
        // Another row chosen or a value changed: only the rows that look different are put back and
        // uploaded (redrawing the panel on each press lagged on the console).
        frame_begin(KIND_SETTINGS, key);
        g_dirty_all = 0;
        for (int i = 0; i < n; i++) {
            if (!row_paint(labels, values, i, sel)) continue;
            int y = SP_ROW_Y + i * SP_ROW_H - 6;
            copy_rect(g_over, C, SP_X + 30, y, SP_W - 60, SP_ROW_H);
            dirty_add(SP_X + 30, y, SP_W - 60, SP_ROW_H);
        }
        g_over_key = key;
    } else if (!over_load(key, KIND_SETTINGS)) {
        frame_begin(KIND_OTHER, 0);
        dim_background(); // the menu behind, without its selection
        draw_settings_page(labels, values, n, sel);
        over_save(key);
        frame_begin(KIND_SETTINGS, key);
        g_dirty_all = 1;
    }
    if (sel >= 0 && sel < n) {
        int glow = (int)(180.0f + 75.0f * (0.5f + 0.5f * sinf(t * 6.0f)));
        rect(SP_X + 30, SP_ROW_Y + sel * SP_ROW_H - 4, SP_W - 60, 4, WHITE, 255 - glow);
        drawn_over(SP_X + 30, SP_ROW_Y + sel * SP_ROW_H - 4, SP_W - 60, 4);
    }
}

static void draw_settings_page(const char* const* labels, const char* const* values, int n, int sel) {
    int h = 100 + n * SP_ROW_H + 100;
    panel(SP_X, SP_Y, SP_W, h, "Settings");
    for (int i = 0; i < n; i++) {
        g_row_shown[i] = 0; // the page was just cleared
        row_paint(labels, values, i, sel);
    }
    g_rows_on_page = n;
    ftext_c(SP_X + SP_W / 2, SP_Y + h - 92, "up/down choose   left/right or A change   B back", 30, LINK_BLUE, NO_LINE, 2);
    ftext_c(SP_X + SP_W / 2, SP_Y + h - 50, "build " BUILD_ID, 26, WHITE, NO_LINE, 2);
}

void ui_draw_credits(uint8_t* canvas, float t) {
    C = canvas;
    (void)t;
    uint32_t key = g_base_key * 31u + 2u;
    if (!key) key = 2;
    if (g_over && g_over_key == key && frame_begin(KIND_CREDITS, key)) return; // nothing changes
    if (over_load(key, KIND_CREDITS)) return;
    frame_begin(KIND_OTHER, 0);
    dim_background();
    panel(SP_X, SP_Y, SP_W, 620, "Credits");
    const struct { const char* line; uint32_t color; int px; } lines[] = {
        { "Flashplayer Emu", RED, 54 },
        { "Port by Charliebear31", YELLOW, 40 },
        { "", 0, 10 },
        { "Menu music", GREEN, 32 },
        { "\"Cipher\" by Kevin MacLeod (incompetech.com), CC BY", WHITE, 28 },
        { "\"Sneaky Snitch\" by Kevin MacLeod (incompetech.com), CC BY", WHITE, 28 },
        { "\"Not As It Seems\" by Kevin MacLeod (incompetech.com), CC BY", WHITE, 28 },
        { "Flash engine", LINK_BLUE, 32 },
        { "Ruffle - ruffle.rs (MIT / Apache-2.0)", WHITE, 28 },
        { "", 0, 10 },
        { "Also using", PURPLE, 32 },
        { "wasm2c (WABT), devkitPro / wut, minimp3,", WHITE, 28 },
        { "CafeGLSL, Chewy font (Apache-2.0)", WHITE, 28 },
    };
    // A line of size px needs about 1.2 px (letters with descenders and outline): 140..~540.
    int y = SP_Y + 96;
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        const char* s = lines[i].line;
        if (s[0]) ftext_c(SP_X + SP_W / 2, y, s, lines[i].px, lines[i].color, i == 0 ? YELLOW : NO_LINE, 2);
        y += s[0] ? lines[i].px * 6 / 5 : lines[i].px;
    }
    ftext_c(SP_X + SP_W / 2, SP_Y + 620 - 62, "A or B back", 30, LINK_BLUE, NO_LINE, 2);
    over_save(key);
    frame_begin(KIND_CREDITS, key);
    g_dirty_all = 1;
}

void ui_set_theme(int theme) {
    if (theme < 0 || theme >= UI_THEME_COUNT || theme == g_theme) return;
    g_theme = theme;
    T = &THEMES[theme];
    // Everything cached was drawn in the old colours.
    g_header_games = -1;
    g_base_key = 0;
    g_dim_key = 0;
    g_over_key = 0;
    memset(g_row_key, 0, sizeof(g_row_key));
    memset(g_row_shown, 0, sizeof(g_row_shown));
    g_kind = KIND_OTHER;
}

void ui_cursor_pixels(uint8_t* rgba) {
    static const char* const ART[] = {
        "kk..............",
        "kwk.............",
        "kwwk............",
        "kwwwk...........",
        "kwwwwk..........",
        "kwwwwwk.........",
        "kwwwwwwk........",
        "kwwwwwwwk.......",
        "kwwwwwwwwk......",
        "kwwwwwwwwwk.....",
        "kwwwwwwwwwwk....",
        "kwwwwwwwwwwwk...",
        "kwwwwwwwkkkkkk..",
        "kwwwkwwwk.......",
        "kwwk.kwwwk......",
        "kwk..kwwwk......",
        "kk....kwwwk.....",
        "......kwwwk.....",
        ".......kkk......",
    };
    memset(rgba, 0, UI_CURSOR_W * UI_CURSOR_H * 4);
    const int s = 3, scale_den = 2; // 1.5x, so it's easy to see on the TV
    for (int y = 0; y < UI_CURSOR_H; y++)
        for (int x = 0; x < UI_CURSOR_W; x++) {
            int ay = y * scale_den / s, ax = x * scale_den / s;
            if (ay >= (int)(sizeof(ART) / sizeof(ART[0]))) continue;
            size_t len = strlen(ART[ay]);
            char p = (size_t)ax < len ? ART[ay][ax] : '.';
            if (p == '.') continue;
            uint8_t v = p == 'w' ? 255 : 0;
            uint8_t* o = rgba + (y * UI_CURSOR_W + x) * 4;
            o[0] = o[1] = o[2] = v;
            o[3] = 255;
        }
}

// ---------------------------------------------------------------- on-screen keyboard
// 13 columns, 4 rows; cells are 58 x 56.
typedef struct { const char* label; uint32_t code; uint8_t row, col, span; } OskKey;
static const OskKey OSK[UI_OSK_KEYS] = {
    { "esc", RW_KEY_ESCAPE, 0, 0, 1 }, { "1", '1', 0, 1, 1 }, { "2", '2', 0, 2, 1 }, { "3", '3', 0, 3, 1 },
    { "4", '4', 0, 4, 1 }, { "5", '5', 0, 5, 1 }, { "6", '6', 0, 6, 1 }, { "7", '7', 0, 7, 1 }, { "8", '8', 0, 8, 1 },
    { "9", '9', 0, 9, 1 }, { "0", '0', 0, 10, 1 }, { "back", RW_KEY_BACKSPACE, 0, 11, 2 },
    { "tab", RW_KEY_TAB, 1, 0, 1 }, { "Q", 'q', 1, 1, 1 }, { "W", 'w', 1, 2, 1 }, { "E", 'e', 1, 3, 1 }, { "R", 'r', 1, 4, 1 },
    { "T", 't', 1, 5, 1 }, { "Y", 'y', 1, 6, 1 }, { "U", 'u', 1, 7, 1 }, { "I", 'i', 1, 8, 1 }, { "O", 'o', 1, 9, 1 },
    { "P", 'p', 1, 10, 1 }, { "enter", RW_KEY_ENTER, 1, 11, 2 },
    { "shift", RW_KEY_SHIFT, 2, 0, 2 }, { "A", 'a', 2, 2, 1 }, { "S", 's', 2, 3, 1 }, { "D", 'd', 2, 4, 1 }, { "F", 'f', 2, 5, 1 },
    { "G", 'g', 2, 6, 1 }, { "H", 'h', 2, 7, 1 }, { "J", 'j', 2, 8, 1 }, { "K", 'k', 2, 9, 1 }, { "L", 'l', 2, 10, 1 },
    { "^", RW_KEY_UP, 2, 11, 1 }, { "X", 0, 2, 12, 1 },
    { "ctrl", RW_KEY_CONTROL, 3, 0, 2 }, { "Z", 'z', 3, 2, 1 }, { "X", 'x', 3, 3, 1 }, { "C", 'c', 3, 4, 1 }, { "V", 'v', 3, 5, 1 },
    { "B", 'b', 3, 6, 1 }, { "N", 'n', 3, 7, 1 }, { "M", 'm', 3, 8, 1 }, { "spc", ' ', 3, 9, 1 },
    { "<", RW_KEY_LEFT, 3, 10, 1 }, { "v", RW_KEY_DOWN, 3, 11, 1 }, { ">", RW_KEY_RIGHT, 3, 12, 1 }, { "", 0xffffffffu, 2, 1, 0 },
};

uint32_t ui_osk_code(int key) {
    return key >= 0 && key < UI_OSK_KEYS ? OSK[key].code : 0xffffffffu;
}

int ui_osk_key_at(int x, int y) {
    x -= UI_OSK_X + 7;
    y -= UI_OSK_Y + 8;
    if (x < 0 || y < 0) return -1;
    int col = x / 58, row = y / 56;
    for (int i = 0; i < UI_OSK_KEYS; i++)
        if (OSK[i].row == row && col >= OSK[i].col && col < OSK[i].col + OSK[i].span) return i;
    return -1;
}

void ui_draw_osk(uint8_t* canvas, const uint8_t* held) {
    C = canvas;
    rrect(0, 0, UI_OSK_W, UI_OSK_H, 12, RED);
    rrect(3, 3, UI_OSK_W - 6, UI_OSK_H - 6, 10, PAGE_BG);
    for (int i = 0; i < UI_OSK_KEYS; i++) {
        const OskKey* k = &OSK[i];
        if (!k->span) continue;
        int x = 7 + k->col * 58, y = 8 + k->row * 56, w = k->span * 58 - 4;
        int special = k->span > 1 || !k->code || k->code > 255;
        uint32_t c = held[i] ? YELLOW : !k->code ? RED : special ? darker(BLUE, 75) : darker(BLUE, 45);
        rrect(x, y, w, 52, 8, c);
        int px = k->label[1] ? 22 : 30;
        ftext_c(x + w / 2, y + (k->label[1] ? 10 : 4), k->label, px, held[i] ? 0x000000 : WHITE, NO_LINE, 0);
    }
}

void ui_draw_osk_tab(uint8_t* canvas, int open) {
    C = canvas;
    int y = UI_OSK_TAB_CANVAS_Y;
    rect(0, y, UI_OSK_TAB_W, UI_OSK_TAB_H, 0x000000, 255);
    rrect(0, y, UI_OSK_TAB_W - 2, UI_OSK_TAB_H - 2, 8, open ? YELLOW : RED);
    rrect(2, y + 2, UI_OSK_TAB_W - 6, UI_OSK_TAB_H - 6, 6, darker(BLUE, 45));
    // A little keyboard.
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 4; k++) {
            if (r == 2 && (k == 0 || k == 3)) continue;
            rect(7 + k * 7, y + 13 + r * 8, r == 2 ? 7 : 5, 5, WHITE, 255);
        }
}

// ---------------------------------------------------------------- the GamePad's own screen (Jackbox games)

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

// The game's fonts, one per kind of text (UI_PAD_FONT_*); a kind without its own uses the main text's.
static stbtt_fontinfo g_pad_fonts[UI_PAD_FONTS];
static int g_pad_fonts_on[UI_PAD_FONTS];
static stbtt_fontinfo g_pad_font; // (the one in use)
static int g_pad_font_on;

static void use_font(int kind) {
    if (kind < 0 || kind >= UI_PAD_FONTS || !g_pad_fonts_on[kind]) kind = UI_PAD_FONT_TEXT;
    g_pad_font_on = g_pad_fonts_on[kind];
    if (g_pad_font_on) g_pad_font = g_pad_fonts[kind];
}

void ui_set_pad_font_kind(int kind, const unsigned char* ttf) {
    if (kind < 0 || kind >= UI_PAD_FONTS) return;
    g_pad_fonts_on[kind] = ttf && stbtt_InitFont(&g_pad_fonts[kind], ttf, stbtt_GetFontOffsetForIndex(ttf, 0));
    use_font(UI_PAD_FONT_TEXT);
}

void ui_set_pad_font(const unsigned char* ttf) {
    ui_set_pad_font_kind(UI_PAD_FONT_TEXT, ttf);
}

// The game's font at about the size Chewy has at px (its letters are a little bigger for the size).
static float pad_scale(int px) {
    return stbtt_ScaleForMappingEmToPixels(&g_pad_font, (float)px * 1.08f);
}

static int ttf_w(const char* s, int px) {
    float sc = pad_scale(px), w = 0;
    for (const char* p = s; *p; p++) {
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&g_pad_font, (unsigned char)*p, &adv, &lsb);
        w += (float)adv * sc;
        if (p[1]) w += (float)stbtt_GetCodepointKernAdvance(&g_pad_font, (unsigned char)*p, (unsigned char)p[1]) * sc;
    }
    return (int)(w + 0.5f);
}

// The cell's top at y, like ftext: an outline (unless NO_LINE) made of the letters drawn around their place, then
// the fill.
static void ttf_text(int x, int y, const char* s, int px, uint32_t fill, uint32_t line) {
    float sc = pad_scale(px);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&g_pad_font, &asc, &desc, &gap);
    int base = y + (int)((float)px * 1.3f - (float)(asc - desc) * sc) / 2 + (int)((float)asc * sc);
    int r = line == NO_LINE ? 0 : (px >= 40 ? 3 : 2);
    static const int OFF[8][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 }, { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };
    for (int pass = r ? 0 : 1; pass < 2; pass++) {
        float pen = (float)x;
        for (const char* p = s; *p; p++) {
            int cp = (unsigned char)*p, adv, lsb, x0, y0, x1, y1;
            stbtt_GetCodepointHMetrics(&g_pad_font, cp, &adv, &lsb);
            stbtt_GetCodepointBitmapBox(&g_pad_font, cp, sc, sc, &x0, &y0, &x1, &y1);
            int gw = x1 - x0, gh = y1 - y0;
            if (gw > 0 && gh > 0 && gw < 512 && gh < 512) {
                uint8_t* m = (uint8_t*)malloc((size_t)gw * gh);
                if (m) {
                    stbtt_MakeCodepointBitmap(&g_pad_font, m, gw, gh, gw, sc, sc, cp);
                    int gx = (int)pen + x0, gy = base + y0;
                    for (int o = 0; o < (pass ? 1 : 8); o++) {
                        int dx = pass ? 0 : OFF[o][0] * r, dy = pass ? 0 : OFF[o][1] * r;
                        for (int yy = 0; yy < gh; yy++)
                            for (int xx = 0; xx < gw; xx++)
                                if (m[yy * gw + xx]) blend_px(gx + xx + dx, gy + yy + dy, pass ? fill : line, m[yy * gw + xx]);
                    }
                    free(m);
                }
            }
            pen += (float)adv * sc;
            if (p[1]) pen += (float)stbtt_GetCodepointKernAdvance(&g_pad_font, cp, (unsigned char)p[1]) * sc;
        }
    }
}

static int pad_text_w(const char* s, int px) {
    return g_pad_font_on ? ttf_w(s, px) : ftext_w(s, px);
}

// Text drawn with its coverage kept in alpha (the GamePad's picture is see-through around its buttons).
static void ftext_over(int x, int y, const char* s, int px, uint32_t fill, uint32_t line, int shadow) {
    if (g_pad_font_on) {
        if (shadow) ttf_text(x + shadow, y + shadow, s, px, 0x000000, line == NO_LINE ? NO_LINE : 0x000000);
        ttf_text(x, y, s, px, fill, line);
        return;
    }
    int sprite = g_sprite;
    TextSprite* sp = text_sprite(s, px, fill, line, shadow); // (turns g_sprite off)
    g_sprite = sprite;
    if (!sp) return;
    for (int yy = 0; yy < sp->h; yy++) {
        const uint8_t* src = sp->px + (size_t)yy * sp->w * 4;
        for (int xx = 0; xx < sp->w; xx++, src += 4)
            if (src[3]) blend_px(x + sp->ox + xx, y + yy, (uint32_t)src[0] << 16 | (uint32_t)src[1] << 8 | src[2], src[3]);
    }
}

static void ftext_over_c(int cx, int y, const char* s, int px, uint32_t fill, uint32_t line, int shadow) {
    ftext_over(cx - pad_text_w(s, px) / 2, y, s, px, fill, line, shadow);
}

// Rounded rectangle at any opacity.
static void rrect_a(int x, int y, int w, int h, int r, uint32_t rgb, int a) {
    rect(x, y + r, w, h - 2 * r, rgb, a);
    for (int i = 0; i < r; i++) {
        float d = (float)r - (float)i - 0.5f;
        int in = r - (int)sqrtf((float)(r * r) - d * d);
        rect(x + in, y + i, w - 2 * in, 1, rgb, a);
        rect(x + in, y + h - 1 - i, w - 2 * in, 1, rgb, a);
    }
}

// Layout (for a w x h GamePad screen, normally 854 x 480).
#define PAD_TOP 150                   // the settings panel's top
#define PAD_VOL_Y(k) (PAD_TOP + 18 + (k) * 56)
#define PAD_SW_Y(k) (PAD_TOP + 14 + (k) * 46)
#define PAD_BTN 46

static int g_pad_three; // Settings, Start and the player's button below (else the first and the last)

static void pad_rect(int id, int w, int h, int* r) {
    int x = 0, y = 0, rw = 0, rh = 0;
    if (id == UI_PAD_MENU) { rw = 190; rh = 46; x = w - rw - 8; y = 8; }
    else if (id == UI_PAD_SHOW_GAME || id == UI_PAD_BACK) { rw = 250; rh = 52; x = w - rw - 16; y = 18; }
    else if (id == UI_PAD_SETTINGS) { rw = g_pad_three ? 180 : 250; rh = 58; x = 14; y = h - rh - 10; }
    else if (id == UI_PAD_START) { rw = 260; rh = 58; x = 14 + 192; y = h - rh - 10; }
    else if (id == UI_PAD_CONTROLLER) { x = 14 + (g_pad_three ? 192 + 272 : 262); rw = w - 14 - x; rh = 58; y = h - rh - 10; }
    else if (id == UI_PAD_TV_SETTINGS) { rw = w - 28; rh = 58; x = 14; y = h - rh - 10; }
    else if (id == UI_PAD_KEEP) { rw = 300; rh = 44; x = 40 + 220 - rw / 2; y = PAD_TOP + 172; }
    else if (id == UI_PAD_ROOM) { rw = 260; rh = 96; x = 40 + 220 - rw / 2; y = PAD_TOP + 66; }
    else if (id >= UI_PAD_SW) { rw = 104; rh = 40; x = w - rw - 26; y = PAD_SW_Y(id - UI_PAD_SW); }
    else if (id >= UI_PAD_VOL) {
        int k = (id - UI_PAD_VOL) / 2, plus = (id - UI_PAD_VOL) & 1;
        rw = rh = PAD_BTN;
        x = plus ? 420 : 186;
        y = PAD_VOL_Y(k) - 4;
    }
    r[0] = x; r[1] = y; r[2] = rw; r[3] = rh;
}

int ui_gamepad_hit(const UiPad* p, int w, int h, int x, int y) {
    int ids[4 + 2 * UI_PAD_VOLS + UI_PAD_SWITCHES + 2], n = 0;
    g_pad_three = p->can_start;
    if (p->mirror) {
        ids[n++] = UI_PAD_MENU;
    } else if (p->settings) {
        for (int k = 0; k < UI_PAD_VOLS; k++)
            if (p->vol[k] >= 0) { ids[n++] = UI_PAD_VOL + 2 * k; ids[n++] = UI_PAD_VOL + 2 * k + 1; }
        for (int k = 0; k < UI_PAD_SWITCHES; k++)
            if (p->sw[k] >= 0) ids[n++] = UI_PAD_SW + k;
        if (p->tv_settings) ids[n++] = UI_PAD_TV_SETTINGS;
        ids[n++] = UI_PAD_BACK;
    } else {
        if (p->room && p->room[0] && p->room_hidden) ids[n++] = UI_PAD_ROOM;
        if (p->room && p->room[0] && p->room_revealed) ids[n++] = UI_PAD_KEEP;
        ids[n++] = UI_PAD_SETTINGS;
        if (p->can_start) ids[n++] = UI_PAD_START;
        ids[n++] = UI_PAD_CONTROLLER;
        ids[n++] = UI_PAD_SHOW_GAME;
    }
    for (int i = 0; i < n; i++) {
        int r[4];
        pad_rect(ids[i], w, h, r);
        // (a little room around each: fingers are wide)
        if (x >= r[0] - 6 && x < r[0] + r[2] + 6 && y >= r[1] - 4 && y < r[1] + r[3] + 4) return ids[i];
    }
    return -1;
}

static void pad_button(int id, int w, int h, uint32_t rgb, const char* label, int px, int lit) {
    int r[4];
    pad_rect(id, w, h, r);
    rrect_a(r[0] + 3, r[1] + 4, r[2], r[3], r[3] / 3, 0x000000, 120);
    rrect_a(r[0], r[1], r[2], r[3], r[3] / 3, lit ? WHITE : rgb, 255);
    if (lit) rrect_a(r[0] + 4, r[1] + 4, r[2] - 8, r[3] - 8, (r[3] - 8) / 3, rgb, 255);
    use_font(UI_PAD_FONT_BUTTON);
    while (px > 16 && pad_text_w(label, px) > r[2] - 20) px -= 2;
    ftext_over_c(r[0] + r[2] / 2, r[1] + (r[3] - px * 13 / 10) / 2, label, px, WHITE, 0x000000, 0);
    use_font(UI_PAD_FONT_TEXT);
}

void ui_draw_gamepad(uint8_t* canvas, int w, int h, const UiPad* p) {
    uint8_t* saved = C;
    int sw = CW, sh = CH, ssprite = g_sprite;
    C = canvas;
    CW = w;
    CH = h;
    g_sprite = 1;
    g_pad_three = p->can_start;
    memset(canvas, 0, (size_t)w * h * 4);
    if (p->mirror) {
        pad_button(UI_PAD_MENU, w, h, darker(PURPLE, 80), "GamePad menu", 26, p->pressed == UI_PAD_MENU);
    } else {
        // The game's logo (fitted into the top left), or its name.
        if (p->logo && p->logo_w > 0 && p->logo_h > 0) {
            int bw = w - 300, bh = PAD_TOP - 24;
            float s = fminf((float)bw / (float)p->logo_w, (float)bh / (float)p->logo_h);
            if (s > 1.0f) s = 1.0f;
            int dw = (int)((float)p->logo_w * s), dh = (int)((float)p->logo_h * s);
            int ox = 20, oy = 12 + (bh - dh) / 2;
            for (int y = 0; y < dh; y++) {
                const uint8_t* row = p->logo + (size_t)((int)((float)y / s) < p->logo_h ? (int)((float)y / s) : p->logo_h - 1) * p->logo_w * 4;
                for (int x = 0; x < dw; x++) {
                    int sx = (int)((float)x / s);
                    if (sx >= p->logo_w) sx = p->logo_w - 1;
                    const uint8_t* px = row + sx * 4;
                    if (px[3]) blend_px(ox + x, oy + y, (uint32_t)px[0] << 16 | (uint32_t)px[1] << 8 | px[2], px[3]);
                }
            }
        } else if (p->title && p->title[0]) {
            char t[48];
            snprintf(t, sizeof(t), "%s", p->title);
            int px = 60;
            use_font(UI_PAD_FONT_BIG);
            while (px > 30 && pad_text_w(t, px) > w - 320) px -= 4;
            ftext_over(24, (PAD_TOP - px * 13 / 10) / 2, t, px, YELLOW, 0x000000, 4);
            use_font(UI_PAD_FONT_TEXT);
        }
        int panel_h = h - 10 - 58 - 12 - PAD_TOP;
        int room = p->room && p->room[0];
        if (p->settings) {
            pad_button(UI_PAD_BACK, w, h, darker(BLUE, 85), "Back", 26, p->pressed == UI_PAD_BACK);
            // The game's settings (non-volume ones are sent to Jackbox when a room is made: they apply to the next).
            int any = 0;
            for (int k = 0; k < UI_PAD_VOLS; k++) any |= p->vol[k] >= 0;
            for (int k = 0; k < UI_PAD_SWITCHES; k++) any |= p->sw[k] >= 0;
            rrect_a(14, PAD_TOP, w - 28, panel_h, 18, 0x000000, 175);
            if (!any) {
                ftext_over_c(w / 2, PAD_TOP + panel_h / 2 - 40, "The game's settings show here", 30, WHITE, 0x000000, 0);
                ftext_over_c(w / 2, PAD_TOP + panel_h / 2 + 4, "once it has loaded.", 30, WHITE, 0x000000, 0);
            }
            for (int k = 0; k < UI_PAD_VOLS; k++) {
                if (p->vol[k] < 0) continue;
                int y = PAD_VOL_Y(k);
                ftext_over(30, y - 2, p->vol_label[k], 28, WHITE, 0x000000, 0);
                pad_button(UI_PAD_VOL + 2 * k, w, h, darker(RED, 85), "-", 34, p->pressed == UI_PAD_VOL + 2 * k);
                pad_button(UI_PAD_VOL + 2 * k + 1, w, h, darker(GREEN, 75), "+", 34, p->pressed == UI_PAD_VOL + 2 * k + 1);
                int bx = 186 + PAD_BTN + 10, bw = 420 - 10 - bx, by = y + 8, bh = 22;
                rrect_a(bx, by, bw, bh, 8, 0x303030, 255);
                int fill = bw * p->vol[k] / 10;
                if (fill > 0) rrect_a(bx, by, fill, bh, fill < 16 ? fill / 2 : 8, YELLOW, 255);
            }
            for (int k = 0; k < UI_PAD_SWITCHES; k++) {
                if (p->sw[k] < 0) continue;
                int y = PAD_SW_Y(k);
                ftext_over(500, y, p->sw_label[k], 26, WHITE, 0x000000, 0);
                pad_button(UI_PAD_SW + k, w, h, p->sw[k] ? darker(GREEN, 80) : 0x505050, p->sw[k] ? "ON" : "OFF", 26,
                           p->pressed == UI_PAD_SW + k);
            }
            if (p->tv_settings) // (Tab opens the game's own settings only in its lobby)
                pad_button(UI_PAD_TV_SETTINGS, w, h, darker(PURPLE, 80), "Show settings on TV instead", 34,
                           p->pressed == UI_PAD_TV_SETTINGS);
        } else {
            pad_button(UI_PAD_SHOW_GAME, w, h, darker(BLUE, 85), "Show the game here", 24, p->pressed == UI_PAD_SHOW_GAME);
            if (room) {
                // The room: where to join and its code (or, while the game hides it, a button that shows it) on the
                // left, a QR code that opens jackbox.tv on the right.
                rrect_a(14, PAD_TOP, w - 28, panel_h, 18, 0x000000, 175);
                int show_qr = p->qr && p->qr_size > 0;
                int cx = 40 + 220, quiet = 2, mods = p->qr_size + quiet * 2;
                ftext_over_c(cx, PAD_TOP + 14, "Join at jackbox.tv", 30, WHITE, 0x000000, 0);
                if (p->room_hidden) {
                    pad_button(UI_PAD_ROOM, w, h, 0x404040, "Tap to show", 30, p->pressed == UI_PAD_ROOM);
                    ftext_over_c(cx, PAD_TOP + 176, "(the room code is hidden)", 22, WHITE, 0x000000, 0);
                } else {
                    int px = 96;
                    use_font(UI_PAD_FONT_BIG);
                    while (px > 30 && pad_text_w(p->room, px) > 420) px -= 4;
                    ftext_over_c(cx, PAD_TOP + 58 + (96 - px) / 2, p->room, px, YELLOW, 0x000000, 4);
                    use_font(UI_PAD_FONT_TEXT);
                    if (p->room_revealed) {
                        // "Don't auto hide": a box and its words, all one control.
                        int r[4];
                        pad_rect(UI_PAD_KEEP, w, h, r);
                        int lit = p->pressed == UI_PAD_KEEP, bs = 32, bx = r[0] + 10, by = r[1] + (r[3] - bs) / 2;
                        rrect_a(bx, by, bs, bs, 8, lit ? YELLOW : WHITE, 255);
                        rrect_a(bx + 4, by + 4, bs - 8, bs - 8, 6, p->room_keep ? darker(GREEN, 80) : 0x202020, 255);
                        if (p->room_keep)
                            for (int t = 0; t < 4; t++) { // a tick
                                for (int i = 0; i < 7; i++) rect(bx + 8 + i, by + 15 + i + t - 2, 2, 2, WHITE, 255);
                                for (int i = 0; i < 13; i++) rect(bx + 14 + i, by + 21 - i + t - 2, 2, 2, WHITE, 255);
                            }
                        ftext_over(bx + bs + 12, r[1] + (r[3] - 26 * 13 / 10) / 2, "Don't auto hide", 26, WHITE, 0x000000, 0);
                    } else {
                        ftext_over_c(cx, PAD_TOP + 180, "Room code", 26, WHITE, 0x000000, 0);
                    }
                }
                if (show_qr) {
                    int qs = (panel_h - 24) / mods;
                    if (qs < 1) qs = 1;
                    int qside = qs * mods, qx = w - 40 - qside, qy = PAD_TOP + (panel_h - qside) / 2;
                    rect(qx, qy, qside, qside, 0xffffff, 255);
                    for (int y = 0; y < p->qr_size; y++)
                        for (int x = 0; x < p->qr_size; x++)
                            if (p->qr[y * p->qr_size + x]) rect(qx + (x + quiet) * qs, qy + (y + quiet) * qs, qs, qs, 0x000000, 255);
                }
            }
            pad_button(UI_PAD_SETTINGS, w, h, darker(PURPLE, 80), "Settings", 34, p->pressed == UI_PAD_SETTINGS);
            if (p->can_start)
                pad_button(UI_PAD_START, w, h, darker(GREEN, 80), "Start game", 34, p->pressed == UI_PAD_START);
            pad_button(UI_PAD_CONTROLLER, w, h, darker(ORANGE, 85), p->controller, 34, p->pressed == UI_PAD_CONTROLLER);
        }
        if (p->toast) {
            int tw = pad_text_w(p->toast, 30) + 60, th = 84;
            rrect_a((w - tw) / 2, (h - th) / 2, tw, th, 20, WHITE, 255);
            rrect_a((w - tw) / 2 + 4, (h - th) / 2 + 4, tw - 8, th - 8, 18, darker(PURPLE, 70), 255);
            ftext_over_c(w / 2, (h - 39) / 2, p->toast, 30, YELLOW, 0x000000, 0);
        }
    }
    C = saved;
    CW = sw;
    CH = sh;
    g_sprite = ssprite;
}

// ---------------------------------------------------------------- the GamePad as a player (player.h)

// Text as the game sends it: letters outside ASCII too, wrapped and sized to the place it has. A letter the game's
// font hasn't got is drawn in the menu's lettering, or as something like it.
typedef struct {
    int c;
    float adv; // how far on the next one is, at a size of 1 px
    int own;   // in the menu's lettering
} Letter;
#define LETTERS 1700
static Letter g_let[LETTERS];
static int g_let_n;

static int next_letter(const char** s) {
    const unsigned char* p = (const unsigned char*)*s;
    int c = *p, more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (!c) return 0;
    p++;
    if (more) c &= 0x3f >> more;
    for (; more && (*p & 0xc0) == 0x80; more--) c = c << 6 | (*p++ & 0x3f);
    *s = (const char*)p;
    return c ? c : ' ';
}

static const char* stand_in(int c) {
    static const struct { uint16_t from, to; const char* s; } T_[] = {
        { 0xa0, 0xa0, " " }, { 0xa1, 0xa1, "!" }, { 0xa9, 0xa9, "(c)" }, { 0xae, 0xae, "(R)" }, { 0xb0, 0xb0, "o" },
        { 0xb4, 0xb4, "'" }, { 0xbf, 0xbf, "?" }, { 0xc0, 0xc5, "A" }, { 0xc6, 0xc6, "AE" }, { 0xc7, 0xc7, "C" },
        { 0xc8, 0xcb, "E" }, { 0xcc, 0xcf, "I" }, { 0xd1, 0xd1, "N" }, { 0xd2, 0xd6, "O" }, { 0xd8, 0xd8, "O" },
        { 0xd9, 0xdc, "U" }, { 0xdd, 0xdd, "Y" }, { 0xdf, 0xdf, "ss" }, { 0xe0, 0xe5, "a" }, { 0xe6, 0xe6, "ae" },
        { 0xe7, 0xe7, "c" }, { 0xe8, 0xeb, "e" }, { 0xec, 0xef, "i" }, { 0xf1, 0xf1, "n" }, { 0xf2, 0xf6, "o" },
        { 0xf8, 0xf8, "o" }, { 0xf9, 0xfc, "u" }, { 0xfd, 0xfd, "y" }, { 0xff, 0xff, "y" }, { 0x152, 0x152, "OE" },
        { 0x153, 0x153, "oe" }, { 0x200b, 0x200f, "" }, { 0x2010, 0x2015, "-" }, { 0x2018, 0x201b, "'" },
        { 0x201c, 0x201f, "\"" }, { 0x2022, 0x2022, "*" }, { 0x2026, 0x2026, "..." }, { 0x2047, 0x2047, "??" },
        { 0x20ac, 0x20ac, "EUR" }, { 0x2122, 0x2122, "TM" }, { 0xfe00, 0xfe0f, "" },
    };
    for (size_t i = 0; i < sizeof(T_) / sizeof(T_[0]); i++)
        if (c >= T_[i].from && c <= T_[i].to) return T_[i].s;
    return "?";
}

static void add_letter(int c) {
    if (g_let_n >= LETTERS) return;
    Letter* l = &g_let[g_let_n];
    l->c = c;
    l->adv = 0;
    l->own = 0;
    if (c != '\n') {
        if (g_pad_font_on && stbtt_FindGlyphIndex(&g_pad_font, c)) {
            float sc = pad_scale(100) / 100.0f;
            int adv, lsb;
            stbtt_GetCodepointHMetrics(&g_pad_font, c, &adv, &lsb);
            l->adv = (float)adv * sc;
            if (g_let_n && !l[-1].own && l[-1].c != '\n')
                l[-1].adv += (float)stbtt_GetCodepointKernAdvance(&g_pad_font, l[-1].c, c) * sc;
        } else {
            l->own = 1;
            l->adv = (float)glyph((char)c)[3] / (float)CHEWY_EM;
        }
    }
    g_let_n++;
}

static void more_letters(const char* s, const char* end) {
    int c;
    while ((!end || s < end) && (c = next_letter(&s))) {
        if (c == '\n' || (c >= 32 && c < 127) || (c > 127 && g_pad_font_on && stbtt_FindGlyphIndex(&g_pad_font, c))) add_letter(c);
        else if (c > 127)
            for (const char* r = stand_in(c); *r; r++) add_letter(*r);
    }
}

static void set_letters(const char* s) {
    g_let_n = 0;
    more_letters(s, NULL);
}

static float letters_w(int from, int to) {
    float w = 0;
    for (int i = from; i < to; i++) w += g_let[i].adv;
    return w;
}

// Letters [from, to) with their cell's top at y, like ftext.
static void draw_letters(int from, int to, float x, int y, int px, uint32_t fill, uint32_t line) {
    static uint8_t m[128 * 128];
    static const int OFF[8][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 }, { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };
    float sc = 0, own = (float)px / (float)CHEWY_EM;
    int base = 0, r = line == NO_LINE ? 0 : px >= 40 ? 3 : 2;
    if (g_pad_font_on) {
        int asc, desc, gap;
        sc = pad_scale(px);
        stbtt_GetFontVMetrics(&g_pad_font, &asc, &desc, &gap);
        base = y + (int)((float)px * 1.3f - (float)(asc - desc) * sc) / 2 + (int)((float)asc * sc);
    }
    for (int pass = r ? 0 : 1; pass < 2; pass++) {
        float pen = x;
        for (int i = from; i < to; i++) {
            const Letter* l = &g_let[i];
            if (l->own && l->c != ' ') {
                const int16_t* gl = glyph((char)l->c);
                glyph_mask(pass ? chewy_fill : chewy_line, gl, pen + (float)gl[2] * own, (float)y, own, pass ? fill : line, 255);
            } else if (!l->own && l->c != ' ' && l->c != '\n') {
                int x0, y0, x1, y1;
                stbtt_GetCodepointBitmapBox(&g_pad_font, l->c, sc, sc, &x0, &y0, &x1, &y1);
                int gw = x1 - x0, gh = y1 - y0;
                if (gw > 0 && gh > 0 && gw <= 128 && gh <= 128) {
                    memset(m, 0, (size_t)gw * gh);
                    stbtt_MakeCodepointBitmap(&g_pad_font, m, gw, gh, gw, sc, sc, l->c);
                    for (int o = 0; o < (pass ? 1 : 8); o++) {
                        int gx = (int)pen + x0 + (pass ? 0 : OFF[o][0] * r), gy = base + y0 + (pass ? 0 : OFF[o][1] * r);
                        for (int yy = 0; yy < gh; yy++)
                            for (int xx = 0; xx < gw; xx++)
                                if (m[yy * gw + xx]) blend_px(gx + xx, gy + yy, pass ? fill : line, m[yy * gw + xx]);
                    }
                }
            }
            pen += l->adv * (float)px;
        }
    }
}

typedef struct { int from, to; float w; } Row; // letters [from, to), and how wide they are at 1 px
#define TEXT_ROWS 24
static int g_word_cut; // a word was too long for its row

// Breaks letters [from, to) into rows no wider than max (at 1 px).
static int wrap(int from, int to, float max, Row* rows, int cap) {
    int n = 0;
    while (from < to && n < cap) {
        while (from < to && g_let[from].c == ' ') from++;
        float w = 0, space_w = 0;
        int i = from, space = -1;
        for (; i < to && g_let[i].c != '\n'; i++) {
            if (g_let[i].c == ' ') {
                space = i;
                space_w = w;
            } else if (w + g_let[i].adv > max && i > from) {
                break;
            }
            w += g_let[i].adv;
        }
        Row* r = &rows[n++];
        r->from = from;
        if (i < to && g_let[i].c != '\n') { // it goes on in the next row
            if (space > from) {
                r->to = space;
                r->w = space_w;
                from = space + 1;
            } else {
                g_word_cut = 1;
                r->to = i;
                r->w = w;
                from = i;
            }
        } else {
            r->to = i;
            r->w = w;
            from = i + 1;
        }
    }
    return from < to ? cap + 1 : n;
}

#define ROW_H(px) ((px) * 5 / 4)

// The same with rows of about the same length: as narrow as it goes without another row.
static int wrap_even(int from, int to, float max, Row* rows) {
    int n = wrap(from, to, max, rows, TEXT_ROWS);
    if (n < 2 || n > TEXT_ROWS) return n > TEXT_ROWS ? TEXT_ROWS : n;
    int cut = g_word_cut;
    float at = max;
    for (float m = max * 0.95f; m > max * 0.4f; m -= max * 0.05f) {
        g_word_cut = cut;
        if (wrap(from, to, m, rows, TEXT_ROWS) != n || g_word_cut != cut) break;
        at = m;
    }
    g_word_cut = cut;
    return wrap(from, to, at, rows, TEXT_ROWS);
}

// A text in the middle of a place, as big as fits (from px down to px_min). Lines of its own (an answer of three)
// stay whole if they can at a size that still reads well.
static void text_block(const char* s, int x, int y, int w, int h, int px, int px_min, uint32_t rgb) {
    Row rows[TEXT_ROWS];
    int n, lines = 1;
    set_letters(s);
    for (int i = 0; i < g_let_n; i++) lines += g_let[i].c == '\n';
    for (int whole = lines > 1; whole >= 0; whole--) {
        int least = whole && px_min < 20 ? 20 : px_min, k = px;
        for (;; k--) {
            g_word_cut = 0;
            n = wrap(0, g_let_n, (float)w / (float)k, rows, TEXT_ROWS);
            if (!g_word_cut && n <= (whole ? lines : TEXT_ROWS) && n * ROW_H(k) <= h) whole = 0; // (it fits)
            else if (k > least) continue;
            break;
        }
        if (!whole) px = k;
    }
    n = lines > 1 ? n : wrap_even(0, g_let_n, (float)w / (float)px, rows);
    if (n > TEXT_ROWS) n = TEXT_ROWS;
    int top = y + (h - n * ROW_H(px)) / 2;
    for (int i = 0; i < n; i++)
        draw_letters(rows[i].from, rows[i].to, (float)x + ((float)w - rows[i].w * (float)px) / 2, top + i * ROW_H(px), px, rgb, NO_LINE);
}

// One row, as big as fits (at most px): from x on, or (center) in the middle of w.
static void text_row(const char* s, int x, int y, int w, int px, int center, uint32_t rgb, uint32_t line) {
    set_letters(s);
    float tw = letters_w(0, g_let_n);
    int cell = px * 13 / 10;
    while (px > 12 && tw * (float)px > (float)w) px--;
    draw_letters(0, g_let_n, (float)x + (center ? ((float)w - tw * (float)px) / 2 : 0), y + (cell - px * 13 / 10) / 2, px, rgb, line);
}

// Eyes and a mouth, the eyes at (cx, y) and `apart` from the middle.
static void draw_face(float cx, float y, float r, float apart, int pct) {
    uint32_t white = darker(0xffffff, pct), black = 0x15151f;
    for (int k = -1; k <= 1; k += 2) {
        ellipse(cx + (float)k * apart * r, y, 0.16f * r, 0.2f * r, white, 255);
        ellipse(cx + (float)k * apart * r, y + 0.04f * r, 0.08f * r, 0.1f * r, black, 255);
    }
}

// Tee K.O.'s characters, each a few shapes one over the other, in hundredths of their size from the middle: ellipses
// (x, y, half as wide, half as high), triangles and four-cornered ones. TWO: also the other way round on the right.
// Returns 0 if it's none of them.
static int draw_fighter(const char* name, float cx, float cy, float r, int pct) {
    enum { O, V3, V4, FACE, TWO = 8 }; // (FACE: how far down, how far apart)
    typedef struct { uint8_t kind; uint32_t rgb; int8_t at[8]; } Bit;
    static const struct { const char* name; Bit bit[9]; } WHO[] = {
        { "baku", { { O | TWO, 0x6f5fa8, { -72, -52, 30, 34 } }, { O | TWO, 0xe9b7c8, { -72, -50, 16, 20 } }, { O, 0x8f7fcb, { 0, -4, 80, 76 } },
                    { V3 | TWO, 0xfff6dc, { -36, 38, -18, 44, -38, 74 } }, { O, 0x7a6ab8, { 0, 54, 20, 44 } }, { FACE, 0, { -18, 38 } } } },
        { "blueDemon", { { V3 | TWO, 0xf4e2b0, { -62, -46, -24, -70, -66, -104 } }, { O, 0x3a72e0, { 0, 4, 86, 84 } }, { O, 0x15151f, { 0, 46, 42, 18 } },
                         { V3 | TWO, 0xffffff, { -34, 60, -14, 60, -24, 32 } }, { V4 | TWO, 0x1d3f8c, { -52, -46, -10, -26, -10, -16, -54, -34 } }, { FACE, 0, { -6, 30 } } } },
        { "bun", { { O, 0xd9c39c, { 0, 24, 96, 66 } }, { O, 0xf8ecd6, { 0, 16, 92, 64 } }, { O, 0xf8ecd6, { 0, -38, 42, 30 } }, { O, 0xd9c39c, { 0, -60, 16, 11 } },
                   { O | TWO, 0xf2b2a4, { -56, 34, 14, 9 } }, { O, 0x15151f, { 0, 40, 14, 7 } }, { FACE, 0, { 14, 30 } } } },
        { "cat", { { V3 | TWO, 0x5c5c70, { -84, -96, -80, -10, -16, -66 } }, { V3 | TWO, 0xe9a5b5, { -74, -76, -70, -30, -36, -60 } }, { O, 0x74748c, { 0, 10, 86, 78 } },
                   { O | TWO, 0xe8e8f0, { -16, 44, 22, 18 } }, { V3, 0xe07a90, { -9, 28, 9, 28, 0, 40 } }, { V4 | TWO, 0xe8e8f0, { -98, 30, -98, 34, -40, 44, -40, 41 } },
                   { FACE, 0, { -2, 34 } } } },
        { "catfish", { { V3, 0x3f6673, { 0, -104, -34, -40, 34, -40 } }, { V4 | TWO, 0x3f6673, { -100, 70, -94, 76, -40, 42, -44, 32 } }, { V4 | TWO, 0x3f6673, { -104, 20, -102, 28, -40, 38, -42, 28 } },
                       { O, 0x588a9b, { 0, 0, 82, 64 } }, { O, 0xc9dde0, { 0, 36, 58, 28 } }, { O, 0x15151f, { 0, 32, 42, 8 } }, { FACE, 0, { -14, 46 } } } },
        { "crow", { { V3, 0x23232f, { -10, -104, -30, -60, 14, -66 } }, { V3, 0x23232f, { 18, -100, -6, -60, 32, -58 } }, { O, 0x2f2f40, { 0, 6, 80, 82 } }, { V4 | TWO, 0x23232f, { -76, -4, -104, 60, -72, 62, -52, 40 } },
                    { V3, 0xd98f1a, { -26, 26, 26, 26, 0, 76 } }, { V3, 0xffb82e, { -30, 22, 30, 22, 0, 50 } }, { FACE, 0, { -8, 32 } } } },
        { "dog", { { O, 0xd49a58, { 0, 4, 80, 82 } }, { O | TWO, 0x7c4a24, { -76, -8, 24, 56 } }, { O, 0xf5dfbe, { 0, 42, 44, 34 } }, { O, 0x15151f, { 0, 24, 18, 12 } },
                   { O, 0xe8707c, { 0, 66, 12, 16 } }, { FACE, 0, { -14, 34 } } } },
        { "fire", { { V3, 0xe8401c, { -20, -104, -78, 10, 40, 0 } }, { V3 | TWO, 0xe8401c, { -86, -50, -84, 40, -30, 20 } }, { O, 0xe8401c, { 0, 30, 84, 64 } }, { V3, 0xffa21c, { 8, -56, -46, 26, 48, 26 } },
                    { O, 0xffa21c, { 0, 42, 58, 48 } }, { O, 0xffe45c, { 0, 60, 34, 28 } }, { O, 0x15151f, { 0, 62, 14, 7 } }, { FACE, 0, { 28, 28 } } } },
        { "fox", { { V3 | TWO, 0xe06a22, { -86, -100, -84, 0, -8, -60 } }, { V3 | TWO, 0x3a2418, { -80, -84, -74, -52, -52, -66 } }, { O, 0xef7d2c, { 0, 4, 86, 74 } }, { O | TWO, 0xfff2e2, { -46, 34, 34, 32 } },
                   { V3, 0xfff2e2, { -40, 30, 40, 30, 0, 90 } }, { O, 0x15151f, { 0, 74, 13, 10 } }, { FACE, 0, { 0, 36 } } } },
        { "hair", { { V4 | TWO, 0x3a2416, { -80, -30, -90, 98, -52, 80, -40, 0 } }, { V4, 0x3a2416, { -46, 30, -34, 102, 34, 102, 46, 30 } }, { O, 0x53351f, { 0, -8, 82, 86 } }, { V4 | TWO, 0x6e4a2c, { -8, -92, -4, -92, -46, -20, -58, -20 } },
                    { O, 0xf0c8a0, { 0, 14, 44, 30 } }, { O, 0x15151f, { 0, 34, 12, 5 } }, { FACE, 0, { 10, 22 } } } },
        { "kappa", { { O, 0x57a83f, { 0, 14, 82, 78 } }, { V3 | TWO, 0x24421c, { -84, -30, -30, -62, -62, 8 } }, { V3 | TWO, 0x24421c, { -46, -56, 0, -62, -22, -6 } }, { O, 0x24421c, { 0, -56, 66, 20 } },
                     { O, 0x9fe0f2, { 0, -64, 46, 13 } }, { V4, 0xf5cf3c, { -30, 34, 30, 34, 18, 58, -18, 58 } }, { FACE, 0, { 12, 38 } } } },
        { "monkey", { { O | TWO, 0x6e4425, { -80, -6, 24, 28 } }, { O | TWO, 0xe9bf94, { -80, -6, 13, 16 } }, { O, 0x83532f, { 0, 0, 80, 84 } }, { O | TWO, 0xe9bf94, { -28, -12, 34, 32 } },
                      { O, 0xe9bf94, { 0, 40, 52, 36 } }, { O | TWO, 0x15151f, { -7, 26, 3, 4 } }, { O, 0x15151f, { 0, 52, 26, 7 } }, { FACE, 0, { -12, 28 } } } },
        { "raccoon", { { V3 | TWO, 0x6e6e7a, { -80, -92, -82, -14, -22, -66 } }, { O, 0x9a9aa8, { 0, 6, 88, 76 } }, { O | TWO, 0x32323e, { -38, 0, 36, 24 } }, { O, 0xf0f0f4, { 0, 42, 38, 28 } },
                       { O, 0x15151f, { 0, 30, 13, 10 } }, { FACE, 0, { 0, 36 } } } },
        { "redDemon", { { V3, 0xf4e2b0, { -20, -66, 20, -66, 0, -112 } }, { O | TWO, 0x15151f, { -58, -40, 30, 26 } }, { O, 0xdc3a30, { 0, 6, 86, 82 } }, { O, 0x15151f, { 0, 48, 42, 18 } },
                        { V3 | TWO, 0xffffff, { -36, 36, -16, 36, -26, 62 } }, { V4 | TWO, 0x7c1812, { -52, -46, -10, -26, -10, -16, -54, -34 } }, { FACE, 0, { -6, 30 } } } },
        { "snake", { { O, 0x3c8a35, { 0, 72, 92, 28 } }, { O, 0x55b04a, { 0, 48, 74, 26 } }, { O, 0x3c8a35, { 0, 26, 54, 24 } }, { V4, 0xe0344a, { -3, 6, 3, 6, 3, 38, -3, 38 } },
                     { V3 | TWO, 0xe0344a, { -3, 30, 3, 34, -14, 50 } }, { O, 0x66c95a, { 0, -36, 58, 52 } }, { FACE, 0, { -44, 28 } } } },
        { "umbrella", { { V4, 0xd8a86a, { -8, 40, 8, 40, 8, 104, -8, 104 } }, { V3, 0xc23a56, { 0, -108, -84, 48, 84, 48 } }, { V3, 0xe2647c, { 0, -108, -30, 48, 30, 48 } }, { O, 0xc23a56, { 0, 48, 84, 12 } },
                        { O, 0xffffff, { 0, -6, 24, 26 } }, { O, 0x15151f, { 0, -2, 12, 14 } }, { V4, 0xf08a9a, { -12, 26, 12, 26, 10, 66, -10, 66 } } } },
    };
    for (size_t i = 0; i < sizeof(WHO) / sizeof(WHO[0]); i++) {
        if (strcmp(name, WHO[i].name)) continue;
        for (int b = 0; b < 9 && (WHO[i].bit[b].rgb || WHO[i].bit[b].kind); b++) {
            const Bit* bit = &WHO[i].bit[b];
            uint32_t rgb = darker(bit->rgb, pct);
            int kind = bit->kind & ~TWO;
            for (int side = 1; side >= (bit->kind & TWO ? -1 : 1); side -= 2) {
                float at[8];
                for (int k = 0; k < 8; k++) at[k] = (k & 1 ? cy : cx) + (float)bit->at[k] * (k & 1 ? 0.01f : 0.01f * (float)side) * r;
                if (kind == O) ellipse(at[0], at[1], (float)bit->at[2] * 0.01f * r, (float)bit->at[3] * 0.01f * r, rgb, 255);
                else if (kind == FACE) draw_face(cx, cy + (float)bit->at[0] * 0.01f * r, r, (float)bit->at[1] * 0.01f, pct);
                else polygon(at, kind == V3 ? 3 : 4, rgb, 255);
            }
        }
        return 1;
    }
    return 0;
}

// The players' characters, as plain shapes with a face. pct: how bright.
static void draw_character(const char* name, float cx, float cy, float r, int pct) {
    if (draw_fighter(name, cx, cy, r, pct)) return;
    enum { DISC, CACTUS, COFFIN, KITTEN, MOON, POOP, STAR, TEAR, TRICLOPS };
    static const struct { const char* name; uint32_t rgb; int shape; } WHO[] = {
        { "blue", 0x2f7df0, DISC }, { "green", 0x35c24a, DISC }, { "orange", 0xff8c1a, DISC }, { "pink", 0xff7ec0, DISC },
        { "purple", 0x9a45dd, DISC }, { "red", 0xe6332e, DISC }, { "teal", 0x16b8ac, DISC }, { "yellow", 0xffdc2e, DISC },
        { "cactus", 0x3f9b3f, CACTUS }, { "coffin", 0x9a6538, COFFIN }, { "kitten", 0xf0a95a, KITTEN },
        { "moon", 0xe8e4c8, MOON }, { "poop", 0x8f5a2a, POOP }, { "star", 0xffc928, STAR }, { "tear", 0x58bdf5, TEAR },
        { "triclops", 0x9ccc3c, TRICLOPS },
    };
    uint32_t rgb = 0xb0b0b0;
    int shape = DISC;
    for (size_t i = 0; i < sizeof(WHO) / sizeof(WHO[0]); i++)
        if (!strcmp(name, WHO[i].name)) {
            rgb = WHO[i].rgb;
            shape = WHO[i].shape;
        }
    rgb = darker(rgb, pct);
    float eye = -0.12f * r;
    if (shape == CACTUS) {
        rect((int)(cx - 0.8f * r), (int)(cy - 0.05f * r), (int)(1.6f * r), (int)(0.26f * r), rgb, 255);
        ellipse(cx - 0.8f * r, cy - 0.2f * r, 0.17f * r, 0.34f * r, rgb, 255);
        ellipse(cx + 0.8f * r, cy - 0.3f * r, 0.17f * r, 0.4f * r, rgb, 255);
        ellipse(cx, cy, 0.52f * r, r, rgb, 255);
        eye = -0.3f * r;
    } else if (shape == COFFIN) {
        const float at[12] = { cx - 0.42f * r, cy - r, cx + 0.42f * r, cy - r, cx + 0.78f * r, cy - 0.35f * r,
                               cx + 0.42f * r, cy + r, cx - 0.42f * r, cy + r, cx - 0.78f * r, cy - 0.35f * r };
        polygon(at, 6, rgb, 255);
        eye = -0.3f * r;
    } else if (shape == KITTEN) {
        for (int k = -1; k <= 1; k += 2) {
            const float at[6] = { cx + (float)k * 0.85f * r, cy - r, cx + (float)k * 0.9f * r, cy - 0.05f * r, cx + (float)k * 0.15f * r, cy - 0.75f * r };
            polygon(at, 3, rgb, 255);
        }
        ellipse(cx, cy + 0.08f * r, 0.92f * r, 0.86f * r, rgb, 255);
    } else if (shape == POOP) {
        ellipse(cx, cy + 0.6f * r, r, 0.4f * r, rgb, 255);
        ellipse(cx, cy + 0.12f * r, 0.76f * r, 0.4f * r, rgb, 255);
        ellipse(cx, cy - 0.35f * r, 0.5f * r, 0.36f * r, rgb, 255);
        ellipse(cx + 0.05f * r, cy - 0.75f * r, 0.2f * r, 0.26f * r, rgb, 255);
        eye = 0.02f * r;
    } else if (shape == STAR) {
        for (int k = 0; k < 5; k++) {
            float a = -1.5707963f + 1.2566371f * (float)k, in = 0.52f * r;
            const float at[6] = { cx + 1.08f * r * cosf(a), cy + 1.08f * r * sinf(a), cx + in * cosf(a + 0.6283185f), cy + in * sinf(a + 0.6283185f),
                                  cx + in * cosf(a - 0.6283185f), cy + in * sinf(a - 0.6283185f) };
            polygon(at, 3, rgb, 255);
        }
        ellipse(cx, cy, 0.56f * r, 0.56f * r, rgb, 255);
        eye = -0.1f * r;
    } else if (shape == TEAR) {
        const float at[6] = { cx, cy - 1.05f * r, cx + 0.66f * r, cy + 0.02f * r, cx - 0.66f * r, cy + 0.02f * r };
        polygon(at, 3, rgb, 255);
        ellipse(cx, cy + 0.28f * r, 0.72f * r, 0.7f * r, rgb, 255);
        eye = 0.12f * r;
    } else {
        ellipse(cx, cy, 0.95f * r, 0.95f * r, rgb, 255);
        if (shape == MOON) {
            uint32_t dent = darker(rgb, 82);
            ellipse(cx - 0.5f * r, cy - 0.52f * r, 0.17f * r, 0.14f * r, dent, 255);
            ellipse(cx + 0.62f * r, cy + 0.3f * r, 0.14f * r, 0.17f * r, dent, 255);
            ellipse(cx - 0.55f * r, cy + 0.42f * r, 0.11f * r, 0.1f * r, dent, 255);
        }
    }
    uint32_t white = darker(0xffffff, pct), black = 0x15151f;
    for (int k = -1; k <= 1; k++) {
        if (k == 0 && shape != TRICLOPS) continue;
        float ex = cx + (float)k * (shape == TRICLOPS ? 0.42f : 0.24f) * r, ey = cy + eye - (k ? 0 : 0.2f * r);
        ellipse(ex, ey, 0.16f * r, 0.2f * r, white, 255);
        ellipse(ex, ey + 0.04f * r, 0.08f * r, 0.1f * r, black, 255);
    }
    ellipse(cx, cy + eye + 0.42f * r, 0.22f * r, 0.09f * r, black, 255);
}

// Layout (for a w x h GamePad screen, normally 854 x 480).
#define KB_H 232     // the keyboard, at the bottom
#define KB_BG 0x14141f
#define TOP_H 52     // the top row: a heading, buttons on the right
#define CANVAS 416   // where drawings are made: a square
#define CANVAS_X 219
#define CANVAS_Y 58
#define TOOLS_X 646  // the column on its right

static int typing(const PlayerView* v) {
    return v->page == PLAYER_WRITE || v->page == PLAYER_NAME;
}

// Where a control is. 0: the page hasn't got it.
static int player_rect(const PlayerView* v, int id, int w, int h, int* r) {
    int x = 0, y = 0, rw = 0, rh = 0, i;
    if (id == PLAYER_MENU) {
        rw = 124; rh = 42; x = w - rw - 8; y = 6;
    } else if (id >= PLAYER_KEY && id < PLAYER_KEY + PLAYER_KEYS) {
        if (!typing(v)) return 0;
        PlayerKey k = player_key(v, id - PLAYER_KEY);
        x = k.x * w / 20; rw = (k.x + k.w) * w / 20 - x;
        y = h - KB_H + k.row * KB_H / 4; rh = KB_H / 4;
    } else if ((i = id - PLAYER_FIELD) >= 0 && i < PLAYER_FIELDS) {
        if (!typing(v) || i >= v->fields) return 0;
        if (v->page == PLAYER_NAME) { rw = 420; rh = 58; x = (w - rw) / 2; y = 168; }
        else if (v->fields == 1) { x = 14; y = 180; rw = w - 28; rh = 58; }
        else { x = 14; rw = w - 28; rh = 40; y = h - KB_H - 4 - (v->fields - i) * 44 + 4; }
    } else if (id == PLAYER_QUIP) {
        if (v->page != PLAYER_WRITE || !v->quip) return 0;
        rw = 180; rh = 42; x = w - 124 - 8 - 10 - rw; y = 6;
    } else if (id == PLAYER_IDEA) {
        if (!v->idea || (v->page != PLAYER_WRITE && v->page != PLAYER_DRAW)) return 0;
        if (v->page == PLAYER_WRITE) { rw = 210; rh = 42; x = w - 124 - 8 - 10 - rw; y = 6; }
        else { x = TOOLS_X; rw = 198; rh = 58; y = 208; }
    } else if (id == PLAYER_QUOTE) {
        if (!v->quote || (v->page != PLAYER_LOBBY && !v->quoting)) return 0;
        rw = 190; rh = 42; x = w - 124 - 8 - 10 - rw; y = 6;
    } else if (id >= PLAYER_PEN && id <= PLAYER_UNDO) {
        if (v->page != PLAYER_DRAW) return 0;
        if ((i = id - PLAYER_PEN) < PLAYER_PENS) { x = 8 + i % 3 * 68; rw = 66; y = CANVAS_Y + i / 3 * 74; rh = 72; }
        else if ((i = id - PLAYER_WIDTH) >= 0 && i < PLAYER_WIDTHS) { x = 8 + i * 68; rw = 66; y = 288; rh = 72; }
        else if ((i = id - PLAYER_PAPER) >= 0 && i < PLAYER_PAPERS) { x = TOOLS_X - 2 + i % 4 * 51; rw = 49; y = 84 + i / 4 * 58; rh = 56; }
        else if (id == PLAYER_UNDO) { x = 10; rw = 198; y = 376; rh = 96; }
        else return 0;
    } else if (id == PLAYER_SUBMIT) {
        if (v->page != PLAYER_DRAW && v->page != PLAYER_SHIRT) return 0;
        x = TOOLS_X; rw = 198; y = 376; rh = 96;
    } else if ((i = id - PLAYER_TURN) >= 0 && i < 4) {
        if (v->page != PLAYER_SHIRT || v->sent || (i < 2 ? v->drawings : v->slogans) < 2) return 0;
        x = i & 1 ? 548 : 14; rw = 80; y = i < 2 ? 206 : 364; rh = i < 2 ? 116 : 106;
    } else if (id == PLAYER_CANVAS) {
        if (v->page != PLAYER_DRAW) return 0;
        x = CANVAS_X; y = CANVAS_Y; rw = rh = CANVAS;
    } else if ((i = id - PLAYER_PICK) >= 0 && i < PLAYER_AVATARS) {
        if (v->page != PLAYER_LOBBY || i >= v->avatars) return 0;
        int rows = (v->avatars + 7) / 8;
        rw = (w - 28) / 8; rh = rows <= 2 ? 134 : 268 / rows;
        x = 14 + i % 8 * rw; y = TOP_H + 8 + i / 8 * rh;
    } else if ((i = id - PLAYER_CHOICE) >= 0 && i < PLAYER_CHOICES) {
        if (v->page != PLAYER_VOTE || i >= v->choices) return 0;
        int cols = v->choices == 1 ? 1 : v->shirts && v->choices > 4 ? 4 : v->shirts && v->choices == 3 ? 3 : 2;
        int rows = (v->choices + cols - 1) / cols, top = v->prompt[0] ? 156 : TOP_H + 4, area = h - 42 - top;
        rw = (w - 28 - (cols - 1) * 12) / cols; rh = (area - (rows - 1) * 10) / rows;
        x = 14 + i % cols * (rw + 12); y = top + i / cols * (rh + 10);
    } else if ((i = id - PLAYER_BUTTON) >= 0 && i < 3) {
        if (i >= v->buttons) return 0;
        if (v->page == PLAYER_END) { rw = 390; rh = 110; y = 200; }
        else { rw = 340; rh = 62; y = h - rh - 12; }
        x = (w - v->buttons * rw - (v->buttons - 1) * 20) / 2 + i * (rw + 20);
    } else {
        return 0;
    }
    r[0] = x; r[1] = y; r[2] = rw; r[3] = rh;
    return 1;
}

int ui_player_hit(const PlayerView* v, int w, int h, int x, int y) {
    for (int id = PLAYER_KEY; id < PLAYER_IDS; id++) {
        int r[4];
        if (!player_rect(v, id, w, h, r)) continue;
        // (a little room around each, but not between keys)
        int m = id < PLAYER_KEY + PLAYER_KEYS ? 0 : id < PLAYER_QUIP || (id >= PLAYER_PEN && id < PLAYER_UNDO) ? 1 : id == PLAYER_CANVAS ? 8 : 5;
        if (x >= r[0] - m && x < r[0] + r[2] + m && y >= r[1] - m && y < r[1] + r[3] + m) return id;
    }
    return -1;
}

static void player_button(const PlayerView* v, int id, int w, int h, uint32_t rgb, const char* label, int px, int pressed) {
    int r[4];
    if (!player_rect(v, id, w, h, r)) return;
    int lit = pressed == id;
    rrect_a(r[0] + 3, r[1] + 4, r[2], r[3], r[3] / 3, 0x000000, 120);
    rrect_a(r[0], r[1], r[2], r[3], r[3] / 3, lit ? WHITE : rgb, 255);
    if (lit) rrect_a(r[0] + 4, r[1] + 4, r[2] - 8, r[3] - 8, (r[3] - 8) / 3, rgb, 255);
    use_font(UI_PAD_FONT_BUTTON);
    text_row(label, r[0] + 10, r[1] + (r[3] - px * 13 / 10) / 2, r[2] - 20, px, 1, WHITE, 0x000000);
    use_font(UI_PAD_FONT_TEXT);
}

// A key (everything of it opaque: it's also drawn over itself).
static void draw_key(const PlayerView* v, int i, int w, int h, int pressed) {
    int r[4];
    if (!player_rect(v, PLAYER_KEY + i, w, h, r)) return;
    PlayerKey k = player_key(v, i);
    int lit = pressed == PLAYER_KEY + i, off = !k.c || v->sent || v->offline;
    char one[2] = { (char)k.c, 0 };
    const char* label = one;
    uint32_t c = 0x4a4a60, ink = WHITE;
    int px = 32;
    if (k.c < ' ' || k.c == ' ') {
        px = 23;
        c = 0x2f3f66;
        if (k.c == PLAYER_K_SHIFT || !k.c) label = "Shift";
        else if (k.c == PLAYER_K_BACK) label = "Delete";
        else if (k.c == PLAYER_K_SYMBOLS) label = v->symbols ? "ABC" : "123";
        else if (k.c == PLAYER_K_OK) label = player_ok_label(v), c = darker(GREEN, 65), px = 28;
        else label = "Space", c = 0x4a4a60;
        if (k.c == PLAYER_K_SHIFT && v->shift) c = darker(WHITE, 85), ink = 0x181828;
    }
    if (lit) c = YELLOW, ink = 0x181828;
    if (off) c = darker(c, 45), ink = 0x808090;
    rect(r[0], r[1], r[2], r[3], KB_BG, 255);
    rrect_a(r[0] + 3, r[1] + 3, r[2] - 6, r[3] - 6, 8, c, 255);
    use_font(UI_PAD_FONT_BUTTON);
    text_row(label, r[0] + 8, r[1] + (r[3] - px * 13 / 10) / 2, r[2] - 16, px, 1, ink, NO_LINE);
    use_font(UI_PAD_FONT_TEXT);
}

// A line to type in, with what's still free on its right (opaque too).
static void draw_field(const PlayerView* v, int i, int w, int h) {
    int r[4];
    if (!player_rect(v, PLAYER_FIELD + i, w, h, r)) return;
    int on = v->field == i && !v->sent, px = r[3] > 50 ? 32 : 25, left = v->max_len;
    char count[16];
    for (const char* s = v->text[i]; *s; s++) left -= ((unsigned char)*s & 0xc0) != 0x80;
    rrect_a(r[0], r[1], r[2], r[3], 11, on ? YELLOW : 0x77778a, 255);
    rrect_a(r[0] + 4, r[1] + 4, r[2] - 8, r[3] - 8, 8, on ? 0xffffff : 0xd5d5de, 255);
    snprintf(count, sizeof(count), "%d", left);
    int cw = 44, room = r[2] - 34 - cw;
    text_row(count, r[0] + r[2] - cw - 8, r[1] + (r[3] - 22 * 13 / 10) / 2, cw, 22, 1, left <= 5 ? 0xc02020 : 0x8a8a9a, NO_LINE);
    if (!v->text[i][0]) {
        char hint[sizeof(v->hint)];
        snprintf(hint, sizeof(hint), "%s", v->page == PLAYER_NAME ? "" : v->hint);
        if (v->page != PLAYER_NAME && v->fields > 1) snprintf(hint, sizeof(hint), "Line %d", i + 1);
        text_row(hint, r[0] + 22, r[1] + (r[3] - px * 13 / 10) / 2, room, px, 0, 0xb0b0bc, NO_LINE);
    }
    set_letters(v->text[i]);
    float tw = letters_w(0, g_let_n);
    while (px > 12 && tw * (float)px > (float)room) px--;
    int y = r[1] + (r[3] - px * 13 / 10) / 2, x = r[0] + 16;
    draw_letters(0, g_let_n, (float)x, y, px, 0x181828, NO_LINE);
    if (on) rect(x + (int)(tw * (float)px) + 1, y + px / 6, 3, px, darker(BLUE, 90), 255);
}

static void dark_box(int x, int y, int w, int h) {
    rrect_a(x, y, w, h, 14, 0x000000, 180);
}

// ---- drawings (doodle.h). A line is as wide all along and round at its ends and corners. It's drawn piece by piece,
// from one point to the next, and never covers a pixel twice: g_ink says how much of each it covers so far. So it comes
// out the same whether it's drawn all at once, as the pen goes along, or only a part of it over again.

static uint8_t g_ink[CANVAS * CANVAS];

typedef struct { int x0, y0, x1, y1; } Area; // (up to x1 and y1, without them; from its Sheet's corner)
typedef struct {
    int x, y, w, h; // where on the canvas (at most CANVAS wide and high)
    float s;        // pixels to a unit
} Sheet;

static int nothing(const Area* a) {
    return a->x1 <= a->x0 || a->y1 <= a->y0;
}

static Area both(Area a, Area b) {
    if (nothing(&a)) return b;
    if (nothing(&b)) return a;
    return (Area){ a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1 };
}

static Area overlap(Area a, Area b) {
    return (Area){ a.x0 > b.x0 ? a.x0 : b.x0, a.y0 > b.y0 ? a.y0 : b.y0, a.x1 < b.x1 ? a.x1 : b.x1, a.y1 < b.y1 ? a.y1 : b.y1 };
}

// The pixels something from (x0, y0) to (x1, y1), in pixels, can reach.
static Area area_of(const Sheet* at, float x0, float y0, float x1, float y1) {
    return overlap((Area){ (int)floorf(x0) - 1, (int)floorf(y0) - 1, (int)ceilf(x1) + 1, (int)ceilf(y1) + 1 }, (Area){ 0, 0, at->w, at->h });
}

// The same for a line's pieces up to its points [from, n).
static Area line_area(const Sheet* at, const uint32_t* p, int from, int n, float steps, float weight) {
    uint32_t x0 = 0xffff, y0 = 0xffff, x1 = 0, y1 = 0;
    float s = at->s / steps, r = weight * at->s / 2;
    if (from >= n) return (Area){ 0, 0, 0, 0 };
    for (int i = from ? from - 1 : 0; i < n; i++) {
        uint32_t x = p[i] >> 16, y = p[i] & 0xffff;
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
    }
    return area_of(at, (float)x0 * s - r, (float)y0 * s - r, (float)x1 * s + r, (float)y1 * s + r);
}

static void clear_ink(const Area* a) {
    for (int y = a->y0; y < a->y1; y++) memset(g_ink + (size_t)y * CANVAS + a->x0, 0, (size_t)(a->x1 - a->x0));
}

// From (ax, ay) to (bx, by), r pixels to each side.
static void ink_piece(const Sheet* at, const Area* part, float ax, float ay, float bx, float by, float r, uint32_t rgb) {
    int red = (int)(rgb >> 16 & 255), green = (int)(rgb >> 8 & 255), blue = (int)(rgb & 255);
    float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy, per = len2 > 0 ? 1.0f / len2 : 0;
    float out = r + 0.5f, out2 = out * out, in2 = r > 0.5f ? (r - 0.5f) * (r - 0.5f) : -1;
    float left = fminf(ax, bx) - out, right = fmaxf(ax, bx) + out;
    int y0 = (int)floorf(fminf(ay, by) - out), y1 = (int)ceilf(fmaxf(ay, by) + out);
    if (y0 < part->y0) y0 = part->y0;
    if (y1 > part->y1) y1 = part->y1;
    // (a long slanting one: what each row has of it)
    int slant = fabsf(dx) > out * 2 && fabsf(dy) > out * 2;
    float along = slant ? dx / dy : 0, wide = slant ? out * sqrtf(len2) / fabsf(dy) + 1 : 0;
    for (int y = y0; y < y1; y++) {
        float qy = (float)y + 0.5f - ay, lo = left, hi = right;
        if (slant) {
            lo = fmaxf(lo, ax + qy * along - wide);
            hi = fminf(hi, ax + qy * along + wide);
        }
        int x0 = (int)floorf(lo), x1 = (int)ceilf(hi);
        if (x0 < part->x0) x0 = part->x0;
        if (x1 > part->x1) x1 = part->x1;
        uint8_t* ink = g_ink + (size_t)y * CANVAS + x0;
        uint8_t* p = C + ((size_t)(at->y + y) * CW + at->x + x0) * 4;
        for (int x = x0; x < x1; x++, ink++, p += 4) {
            if (*ink == 255) continue;
            float qx = (float)x + 0.5f - ax, t = (qx * dx + qy * dy) * per;
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            float ex = qx - t * dx, ey = qy - t * dy, d2 = ex * ex + ey * ey;
            if (d2 >= out2) continue;
            int c = d2 <= in2 ? 255 : (int)((out - sqrtf(d2)) * 255.0f + 0.5f);
            if (c > 255) c = 255;
            if (c <= *ink) continue;
            int more = c - *ink, rest = 255 - *ink;
            p[0] = (uint8_t)(p[0] + (red - p[0]) * more / rest);
            p[1] = (uint8_t)(p[1] + (green - p[1]) * more / rest);
            p[2] = (uint8_t)(p[2] + (blue - p[2]) * more / rest);
            *ink = (uint8_t)c;
        }
    }
}

// The pieces up to a line's points [from, n) (the first point is a dot).
static void ink_line(const Sheet* at, const Area* part, const uint32_t* p, int from, int n, float steps, float weight, uint32_t rgb) {
    float s = at->s / steps, r = weight * at->s / 2;
    for (int i = from; i < n; i++) {
        uint32_t a = p[i ? i - 1 : 0], b = p[i];
        ink_piece(at, part, (float)(a >> 16) * s, (float)(a & 0xffff) * s, (float)(b >> 16) * s, (float)(b & 0xffff) * s, r, rgb);
    }
}

// The part of a drawing that's in this area, over the paper (which is there already).
static void draw_doodle(const Doodle* d, const Sheet* at, Area part, uint32_t paper) {
    DoodleLine l;
    for (int layer = 0, top = 0; layer <= top; layer++)
        for (const uint32_t* p = doodle_lines(d); (p = doodle_next(d, p, &l));) {
            if (l.layer > top) top = l.layer;
            if (l.layer != layer) continue;
            Area a = overlap(line_area(at, l.p, 0, l.n, d->steps, l.weight), part);
            if (nothing(&a)) continue;
            clear_ink(&a);
            ink_line(at, &a, l.p, 0, l.n, d->steps, l.weight, l.eraser ? paper : l.rgb);
        }
}

// A drawing's place in a square of this size: all of it, in the middle.
static Sheet sheet_in(const Doodle* d, int x, int y, int size) {
    int most = d->w > d->h ? d->w : d->h;
    Sheet at = { .s = (float)size / (float)most };
    at.w = d->w == most ? size : (int)((float)d->w * at.s);
    at.h = d->h == most ? size : (int)((float)d->h * at.s);
    if (at.w < 1) at.w = 1;
    if (at.h < 1) at.h = 1;
    at.x = x + (size - at.w) / 2;
    at.y = y + (size - at.h) / 2;
    return at;
}

int ui_player_pen(const PlayerView* v, int w, int h, float x, float y, float* ux, float* uy) {
    int r[4];
    const Doodle* d = doodle_at(v->canvas);
    if (!d || !player_rect(v, PLAYER_CANVAS, w, h, r)) return 0;
    Sheet at = sheet_in(d, r[0], r[1], r[2]);
    *ux = (x - (float)at.x) / at.s;
    *uy = (y - (float)at.y) / at.s;
    return 1;
}

// The drawing being made, as far as it isn't on the page yet (all: none of it is). Returns 0 if nothing changed, else
// where goes to *changed.
static int draw_canvas(const PlayerView* v, int w, int h, int all, UiRect* changed) {
    static struct {
        int doodle, w, h, lines, paper, line_n;
        uint32_t serial, line_id;
        Area line; // what the line being drawn covers
    } was;
    int r[4];
    const Doodle* d = doodle_at(v->canvas);
    if (!d || !player_rect(v, PLAYER_CANVAS, w, h, r)) return 0;
    Sheet at = sheet_in(d, r[0], r[1], r[2]);
    Area whole = { 0, 0, at.w, at.h }, old = { 0, 0, 0, 0 }, added = old;
    uint32_t paper = player_papers[v->paper];
    int from = was.line_n, other = !all && (was.doodle != v->canvas || was.w != at.w || was.h != at.h);
    if (other) rect(r[0], r[1], r[2], r[3], KB_BG, 255); // (it can have another shape)
    // What has to be drawn over again: where lines came or went, and the line being drawn once it's lifted (it's one of
    // the drawing's now, with fewer points).
    if (all || other || was.paper != v->paper || (was.serial != d->serial && was.serial != d->before)) {
        old = whole;
        from = 0;
    } else {
        DoodleLine l;
        int i = 0, lines = was.lines;
        if (was.serial != d->serial) {
            lines--;
            old = area_of(&at, d->cut[0] * at.s, d->cut[1] * at.s, d->cut[2] * at.s, d->cut[3] * at.s);
        }
        for (const uint32_t* p = doodle_lines(d); (p = doodle_next(d, p, &l)); i++)
            if (i >= lines) old = both(old, line_area(&at, l.p, 0, l.n, d->steps, l.weight));
        if (from && (v->line_id != was.line_id || v->line_n < from)) {
            old = both(old, was.line);
            from = 0;
        }
    }
    if (!nothing(&old)) {
        rect(at.x + old.x0, at.y + old.y0, old.x1 - old.x0, old.y1 - old.y0, paper, 255);
        draw_doodle(d, &at, old, paper);
    }
    if (v->line_n) {
        uint32_t rgb = player_pens[v->pen];
        float weight = player_widths[v->width];
        if (!from) {
            memset(g_ink, 0, sizeof(g_ink));
            was.line = added;
        } else if (!nothing(&old)) {
            clear_ink(&old);
            ink_line(&at, &old, v->line, 0, from, d->steps, weight, rgb);
        }
        added = line_area(&at, v->line, from, v->line_n, d->steps, weight);
        ink_line(&at, &added, v->line, from, v->line_n, d->steps, weight, rgb);
        was.line = both(was.line, added);
    }
    was.doodle = v->canvas;
    was.w = at.w;
    was.h = at.h;
    was.lines = d->lines;
    was.paper = v->paper;
    was.serial = d->serial;
    was.line_id = v->line_id;
    was.line_n = v->line_n;
    old = both(old, added);
    if (nothing(&old)) return 0;
    *changed = other ? (UiRect){ r[0], r[1], r[2], r[3] } : (UiRect){ at.x + old.x0, at.y + old.y0, old.x1 - old.x0, old.y1 - old.y0 };
    return 1;
}

// What there is to draw with, all of it opaque: each is also drawn over itself.
#define TOOLS (PLAYER_SUBMIT - PLAYER_PEN + 2)
static int tool_id(int i) {
    return i == TOOLS - 1 ? PLAYER_IDEA : PLAYER_PEN + i;
}

static void draw_tool(const PlayerView* v, int id, int w, int h, int pressed) {
    int r[4], i, off = v->sent || v->offline, button = id >= PLAYER_UNDO || id == PLAYER_IDEA;
    const Doodle* d = doodle_at(v->canvas);
    if (!player_rect(v, id, w, h, r)) return;
    rect(r[0], r[1], r[2] + (button ? 3 : 0), r[3] + (button ? 4 : 0), KB_BG, 255); // (and a button's shadow)
    if (id == PLAYER_IDEA) {
        player_button(v, id, w, h, off ? 0x404048 : darker(ORANGE, 80), "Give me an idea", 25, pressed);
    } else if (id == PLAYER_UNDO) {
        player_button(v, id, w, h, off || !d || !d->lines ? 0x404048 : darker(BLUE, 80), "Undo", 38, pressed);
    } else if (id == PLAYER_SUBMIT) {
        player_button(v, id, w, h, off || !d || !d->lines ? 0x404048 : darker(GREEN, 75), "Submit", 38, pressed);
    } else {
        int chosen = id == PLAYER_PEN + v->pen || id == PLAYER_WIDTH + v->width || id == PLAYER_PAPER + v->paper;
        int ring = chosen ? 5 : pressed == id ? 4 : 2;
        uint32_t c = chosen ? YELLOW : pressed == id ? WHITE : 0x5a5a70, fill;
        int x = r[0] + 3, y = r[1] + 3, rw = r[2] - 6, rh = r[3] - 6;
        if ((i = id - PLAYER_PEN) < PLAYER_PENS) fill = player_pens[i];
        else if ((i = id - PLAYER_PAPER) >= 0) fill = player_papers[i];
        else fill = player_papers[v->paper];
        if (chosen) x -= 2, y -= 2, rw += 4, rh += 4;
        rrect_a(x, y, rw, rh, 13, off ? darker(c, 50) : c, 255);
        rrect_a(x + ring, y + ring, rw - 2 * ring, rh - 2 * ring, 13 - ring, KB_BG, 255);
        int in = chosen ? ring + 2 : ring;
        rrect_a(x + in, y + in, rw - 2 * in, rh - 2 * in, 13 - in, off ? darker(fill, 50) : fill, 255);
        if ((i = id - PLAYER_WIDTH) >= 0 && i < PLAYER_WIDTHS) { // (as wide as it draws)
            float dot = player_widths[i] * (d ? sheet_in(d, 0, 0, CANVAS).s : 1) / 2;
            uint32_t ink = player_pens[v->pen];
            ellipse((float)x + (float)rw / 2, (float)y + (float)rh / 2, dot + 1.5f, dot + 1.5f, 0x8a8a9a, 255);
            ellipse((float)x + (float)rw / 2, (float)y + (float)rh / 2, dot, dot, off ? darker(ink, 50) : ink, 255);
        }
    }
}

// Moves the sides of a convex shape outwards.
static void grow(const float* xy, int n, float by, float* out) {
    float area = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) area += xy[j * 2] * xy[i * 2 + 1] - xy[i * 2] * xy[j * 2 + 1];
    if (area < 0) by = -by;
    for (int i = 0; i < n; i++) {
        int a = (i + n - 1) % n, b = (i + 1) % n;
        float ux = xy[i * 2] - xy[a * 2], uy = xy[i * 2 + 1] - xy[a * 2 + 1], vx = xy[b * 2] - xy[i * 2], vy = xy[b * 2 + 1] - xy[i * 2 + 1];
        float ul = sqrtf(ux * ux + uy * uy), vl = sqrtf(vx * vx + vy * vy);
        ux /= ul, uy /= ul, vx /= vl, vy /= vl;
        float k = by / (1 + ux * vx + uy * vy); // (the corner of the two moved sides)
        out[i * 2] = xy[i * 2] + (uy + vy) * k;
        out[i * 2 + 1] = xy[i * 2 + 1] - (ux + vx) * k;
    }
}

// A T-shirt, in hundredths of its width from the middle of its top edge: the body and a sleeve.
#define SHIRT_H 0.88f // (how high it is)
#define COLLAR_H 0.044f // (and how far its collar sticks out above that)
static void shirt_shape(float cx, float y, float w, float by, uint32_t rgb) {
    static const float BODY[12] = { -0.15f, 0, 0.15f, 0, 0.31f, 0.055f, 0.295f, SHIRT_H, -0.295f, SHIRT_H, -0.31f, 0.055f };
    static const float SLEEVE[10] = { 0.2f, 0.0175f, 0.33f, 0.062f, 0.49f, 0.31f, 0.375f, 0.385f, 0.24f, 0.2f };
    float at[12], more[12];
    for (int part = -1; part <= 1; part++) { // (a sleeve, the body, the other sleeve)
        int n = part ? 5 : 6;
        for (int i = 0; i < n; i++) {
            at[i * 2] = cx + (part ? SLEEVE[i * 2] * (float)part : BODY[i * 2]) * w;
            at[i * 2 + 1] = y + (part ? SLEEVE : BODY)[i * 2 + 1] * w;
        }
        grow(at, n, by, more);
        polygon(more, n, rgb, 255);
    }
}

// A T-shirt with a drawing (-1: it isn't here yet) and a slogan, as big as fits.
static void draw_shirt(int x, int y, int w, int h, int drawing, uint32_t rgb, const char* slogan) {
    float sw = fminf((float)(w - 8), (float)(h - 8) / (SHIRT_H + COLLAR_H)), cx = (float)x + (float)w / 2;
    float top = (float)y + ((float)h - sw * (SHIRT_H - COLLAR_H)) / 2;
    int light = (int)(rgb >> 16 & 255) * 3 + (int)(rgb >> 8 & 255) * 6 + (int)(rgb & 255) > 1500;
    uint32_t edge = light ? darker(rgb, 60) : 0xb8b8c8, ink = light ? 0x181828 : 0xffffff;
    shirt_shape(cx, top, sw, 3, edge);
    shirt_shape(cx, top, sw, 0, rgb);
    ellipse(cx, top + 0.052f * sw - COLLAR_H * sw, 0.135f * sw, 0.052f * sw, edge, 255);
    ellipse(cx, top + 0.002f * sw, 0.115f * sw, 0.036f * sw, darker(rgb, 55), 255);
    int size = (int)(0.47f * sw);
    if (size > CANVAS) size = CANVAS;
    const Doodle* d = doodle_at(drawing);
    if (d) {
        Sheet at = sheet_in(d, (int)cx - size / 2, (int)(top + 0.09f * sw), size);
        draw_doodle(d, &at, (Area){ 0, 0, at.w, at.h }, rgb);
    } else {
        text_block("...", (int)cx - size / 2, (int)(top + 0.09f * sw), size, size, 60, 20, ink);
    }
    char words[sizeof(((PlayerView*)0)->choice[0])];
    snprintf(words, sizeof(words), "%s", slogan);
    for (char* c = words; *c; c++)
        if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
    text_block(words, (int)(cx - 0.27f * sw), (int)(top + 0.58f * sw), (int)(0.54f * sw), (int)(0.27f * sw), (int)(0.1f * sw), 8, ink);
}

// What the game has to say, line by line (PLAYER_LINE, _HEADER, _ANSWER), as big as fits.
static void draw_message(const char* s, int x, int y, int w, int h) {
    struct { int from, to, kind; } line[TEXT_ROWS];
    Row rows[TEXT_ROWS];
    int n = 0, px = 42, total;
    g_let_n = 0;
    while (*s && n < TEXT_ROWS) {
        const char* end = strchr(s, '\n');
        if (!end) end = s + strlen(s);
        line[n].kind = *s < ' ' ? *s : PLAYER_LINE;
        line[n].from = g_let_n;
        more_letters(*s < ' ' ? s + 1 : s, end);
        line[n++].to = g_let_n;
        s = *end ? end + 1 : end;
    }
    for (;; px--) {
        total = 0;
        g_word_cut = 0;
        for (int i = 0; i < n; i++) {
            int more = wrap(line[i].from, line[i].to, (float)(w - 36) / (float)px, rows, TEXT_ROWS);
            total += (more > TEXT_ROWS ? TEXT_ROWS : more) * ROW_H(px) + (line[i].kind == PLAYER_ANSWER ? 14 : 4);
        }
        if (px <= 14 || (!g_word_cut && total <= h)) break;
    }
    y += (h - total) / 2;
    for (int i = 0; i < n; i++) {
        int k = wrap_even(line[i].from, line[i].to, (float)(w - 36) / (float)px, rows), hh = k * ROW_H(px);
        if (line[i].kind == PLAYER_ANSWER) { // (in a box)
            float wide = 0;
            for (int j = 0; j < k; j++) wide = fmaxf(wide, rows[j].w * (float)px);
            rrect_a(x + (w - (int)wide) / 2 - 18, y + 2, (int)wide + 36, hh + 8, 10, 0xffffff, 255);
            y += 5;
        }
        for (int j = 0; j < k; j++)
            draw_letters(rows[j].from, rows[j].to, (float)x + ((float)w - rows[j].w * (float)px) / 2, y + j * ROW_H(px), px,
                         line[i].kind == PLAYER_ANSWER ? 0x181828 : line[i].kind == PLAYER_HEADER ? YELLOW : WHITE, NO_LINE);
        y += hh + (line[i].kind == PLAYER_ANSWER ? 9 : 4);
    }
}

// Parts of a page that are drawn by themselves when nothing else has changed: the Menu button, and where something is
// chosen what can be pressed, and the T-shirt. (Keys, lines to type in and what's drawn with have their own ways.)
#define PARTS (1 + PLAYER_CHOICES)
#define PART_SHIRT PLAYER_IDS
#define PART_WHICH (PLAYER_IDS + 1) // (+1)

static int part_id(const PlayerView* v, int i) { // (-1: that was all of them)
    static const int SHIRT[PLAYER_CHOICES] = { PART_SHIRT, PART_WHICH, PART_WHICH + 1, PLAYER_TURN, PLAYER_TURN + 1, PLAYER_TURN + 2, PLAYER_TURN + 3, PLAYER_SUBMIT };
    if (!i) return PLAYER_MENU;
    if (v->page == PLAYER_SHIRT && i < PARTS) return SHIRT[i - 1];
    return v->page == PLAYER_VOTE && i <= v->choices ? PLAYER_CHOICE + i - 1 : -1;
}

static int part_rect(const PlayerView* v, int id, int w, int h, int* r) {
    if (id == PART_SHIRT) {
        r[0] = 98; r[1] = TOP_H + 4; r[2] = 446; r[3] = h - TOP_H - 10;
    } else if (id >= PART_WHICH) {
        r[0] = TOOLS_X; r[1] = id == PART_WHICH ? 64 : 158; r[2] = 198; r[3] = 84;
    } else {
        return player_rect(v, id, w, h, r);
    }
    return 1;
}

static void draw_part(const PlayerView* v, int id, int w, int h, int pressed) {
    int r[4], i;
    if (!part_rect(v, id, w, h, r)) return;
    if (id == PLAYER_MENU) {
        player_button(v, id, w, h, darker(PURPLE, 80), v->page == PLAYER_NAME ? "Back" : "Menu", 26, pressed);
    } else if (id == PLAYER_SUBMIT) {
        player_button(v, id, w, h, v->sent || !v->drawings || !v->slogans ? 0x505050 : darker(GREEN, 75), "Submit", 38, pressed);
    } else if (id == PART_SHIRT) {
        draw_shirt(r[0], r[1], r[2], r[3], v->shirts ? v->shirt[0].drawing : -1, v->shirts ? v->shirt[0].rgb : 0x404048, v->choice[0]);
    } else if ((i = id - PART_WHICH) >= 0) {
        char which[48];
        int at = i ? v->slogan_at : v->drawing_at, of = i ? v->slogans : v->drawings;
        dark_box(r[0], r[1], r[2], r[3]);
        text_row(i ? "Slogan" : "Drawing", r[0] + 8, r[1] + 6, r[2] - 16, 25, 1, YELLOW, NO_LINE);
        snprintf(which, sizeof(which), "%d of %d", of ? at + 1 : 0, of);
        text_row(which, r[0] + 8, r[1] + 40, r[2] - 16, 28, 1, WHITE, NO_LINE);
    } else if ((i = id - PLAYER_TURN) >= 0) {
        player_button(v, id, w, h, darker(i < 2 ? BLUE : PURPLE, 80), "", 10, pressed);
        float to = i & 1 ? 1 : -1, cx = (float)(r[0] + r[2] / 2) + 3 * to, cy = (float)(r[1] + r[3] / 2);
        const float arrow[6] = { cx + 18 * to, cy, cx - 14 * to, cy - 24, cx - 14 * to, cy + 24 };
        polygon(arrow, 3, WHITE, 255);
    } else {
        i = id - PLAYER_CHOICE;
        int lit = pressed == id || v->chosen == i, dim = v->sent && v->chosen != i;
        uint32_t fill = v->chosen == i ? darker(GREEN, 65) : darker(i % 4 == 0 || i % 4 == 3 ? BLUE : PURPLE, dim ? 30 : 75);
        rrect_a(r[0], r[1], r[2], r[3], 18, lit ? WHITE : 0x000000, lit ? 255 : 150);
        if (v->shirts) {
            rrect_a(r[0] + 5, r[1] + 5, r[2] - 10, r[3] - 10, 14, v->chosen == i ? fill : 0x2a2440, 255);
            draw_shirt(r[0] + 8, r[1] + 8, r[2] - 16, r[3] - 16, v->shirt[i].drawing, v->shirt[i].rgb, v->choice[i]);
            if (dim) rrect_a(r[0] + 5, r[1] + 5, r[2] - 10, r[3] - 10, 14, 0x000000, 130);
            return;
        }
        rrect_a(r[0] + 5, r[1] + 5, r[2] - 10, r[3] - 10, 14, fill, 255);
        text_block(v->choice[i], r[0] + 16, r[1] + 10, r[2] - 32, r[3] - 20, 44, 13, dim ? 0x9a9a9a : WHITE);
    }
}

static void draw_page(const PlayerView* v, int w, int h, int pressed) {
    const char* top = "";
    char joined[64];
    int top_x = 18, top_w = w - 124 - 40, me = 0, r[4];
    if (typing(v)) {
        top = v->heading;
    } else if (v->page == PLAYER_LOBBY) {
        top = v->avatars ? "Pick your character" : "";
    } else if (v->page == PLAYER_VOTE) {
        top = v->sent ? "" : "Vote for your favorite";
    } else if (v->page == PLAYER_BUSY || v->page == PLAYER_GONE) {
        top = "Play on the GamePad";
    } else if (v->page == PLAYER_DRAW) {
        top = v->prompt[0] ? v->prompt : "Draw something for a T-shirt!";
    } else if (v->page == PLAYER_SHIRT) {
        top = v->sent ? "" : "Put a T-shirt together!";
    }
    if (!top[0] && v->name[0]) { // (who's playing)
        me = v->avatar[0] != 0;
        snprintf(joined, sizeof(joined), "%s", v->name);
        top = joined;
    }
    uint32_t c = YELLOW;
    if (v->offline) {
        top = "Connection lost. Trying again...";
        c = ORANGE;
        me = 0;
    } else if (typing(v) && v->note[0]) {
        top = v->note;
        c = v->bad ? ORANGE : WHITE;
    }
    if (v->page == PLAYER_WRITE && v->quip) top_w -= 190;
    if (v->page == PLAYER_WRITE && v->idea) top_w -= 220;
    if (player_rect(v, PLAYER_QUOTE, w, h, r)) top_w -= 200;
    if (me) {
        draw_character(v->avatar, 36, 27, 22, 100);
        top_x += 52;
        top_w -= 52;
    }
    text_row(top, top_x, 8, top_w, 29, 0, c, 0x000000);
    for (int i = 0, id; (id = part_id(v, i)) >= 0; i++) draw_part(v, id, w, h, pressed);
    player_button(v, PLAYER_QUIP, w, h, v->sent ? 0x505050 : darker(ORANGE, 80), "Safety quip", 25, pressed);
    if (v->page == PLAYER_WRITE) player_button(v, PLAYER_IDEA, w, h, v->sent ? 0x505050 : darker(ORANGE, 80), "Give me an idea", 25, pressed);
    player_button(v, PLAYER_QUOTE, w, h, darker(BLUE, 80), v->quoting ? "Back to lobby" : "Victory quote", 25, pressed);

    if (typing(v)) {
        player_rect(v, PLAYER_FIELD, w, h, r);
        dark_box(14, TOP_H + 4, w - 28, r[1] - 10 - TOP_H);
        text_block(v->prompt, 28, TOP_H + 8, w - 56, r[1] - 18 - TOP_H, 38, 15, WHITE);
        g_sprite = 0; // (from here on it's opaque)
        rect(0, h - KB_H, w, KB_H, KB_BG, 255);
        for (int i = 0; i < v->fields; i++) draw_field(v, i, w, h);
        for (int i = 0; i < PLAYER_KEYS; i++) draw_key(v, i, w, h, pressed);
        g_sprite = 1;
    } else if (v->page == PLAYER_LOBBY) {
        for (int i = 0; i < v->avatars; i++) {
            player_rect(v, PLAYER_PICK + i, w, h, r);
            int mine = !strcmp(v->avatar, v->avatar_name[i]), lit = pressed == PLAYER_PICK + i;
            rrect_a(r[0] + 3, r[1] + 3, r[2] - 6, r[3] - 6, 14, mine ? YELLOW : 0x000000, mine ? 255 : lit ? 230 : 170);
            if (mine) rrect_a(r[0] + 7, r[1] + 7, r[2] - 14, r[3] - 14, 11, 0x2a2440, 255);
            int pct = mine || v->avatar_free[i] ? 100 : 30;
            float cr = (float)(r[3] - 44) / 2;
            draw_character(v->avatar_name[i], (float)r[0] + (float)r[2] / 2, (float)r[1] + 11 + cr, cr, pct);
            char name[24];
            size_t n = 0;
            for (const char* c = v->avatar_name[i]; *c && n + 2 < sizeof(name); c++) { // ("blueDemon": Blue demon)
                if (n && *c >= 'A' && *c <= 'Z') name[n++] = ' ';
                name[n] = !n && *c >= 'a' && *c <= 'z' ? (char)(*c - 32) : n && *c >= 'A' && *c <= 'Z' ? (char)(*c + 32) : *c;
                n++;
            }
            name[n] = 0;
            text_row(name, r[0] + 8, r[1] + r[3] - 32, r[2] - 16, 19, 1, pct == 100 ? WHITE : 0x808080, NO_LINE);
        }
        int y = TOP_H + 8 + 268 + 8, note_h = v->buttons ? 60 : h - 14 - y;
        if (v->note[0]) {
            dark_box(14, y, w - 28, note_h);
            text_block(v->note, 28, y + 2, w - 56, note_h - 4, 34, 15, WHITE);
        }
    } else if (v->page == PLAYER_DRAW) {
        g_sprite = 0; // (opaque)
        rect(0, TOP_H, w, h - TOP_H, KB_BG, 255);
        rect(CANVAS_X - 2, CANVAS_Y - 2, CANVAS + 4, CANVAS + 4, 0x5a5a70, 255);
        rect(CANVAS_X, CANVAS_Y, CANVAS, CANVAS, KB_BG, 255);
        text_row("Shirt color", TOOLS_X, CANVAS_Y - 4, 198, 23, 1, WHITE, NO_LINE);
        for (int i = 0; i < TOOLS; i++) draw_tool(v, tool_id(i), w, h, pressed);
        text_block(v->note, TOOLS_X, 272, 198, 96, 26, 14, v->bad ? ORANGE : WHITE);
        UiRect all;
        draw_canvas(v, w, h, 1, &all);
        g_sprite = 1;
    } else if (v->page == PLAYER_SHIRT) {
        if (v->note[0]) {
            dark_box(TOOLS_X, 258, 198, 104);
            text_block(v->note, TOOLS_X + 8, 262, 182, 96, 27, 14, v->bad ? ORANGE : WHITE);
        }
    } else if (v->page == PLAYER_VOTE) {
        if (v->prompt[0]) {
            dark_box(14, TOP_H + 4, w - 28, 94);
            text_block(v->prompt, 28, TOP_H + 8, w - 56, 86, 36, 14, WHITE);
        }
        text_row(v->note, 14, h - 39, w - 28, 27, 1, v->bad ? ORANGE : WHITE, 0x000000);
    } else if (v->page == PLAYER_END) {
        dark_box(14, TOP_H + 12, w - 28, 116);
        text_block("Thanks for playing!\nPlay again?", 28, TOP_H + 14, w - 56, 112, 40, 20, WHITE);
        if (v->note[0]) {
            int y = v->buttons ? 330 : 200;
            dark_box(14, y, w - 28, 74);
            text_block(v->note, 28, y + 4, w - 56, 66, 34, 15, WHITE);
        }
    } else {
        int bottom = v->buttons ? h - 88 : h - 14;
        dark_box(14, TOP_H + 8, w - 28, bottom - TOP_H - 8);
        draw_message(v->message, 28, TOP_H + 14, w - 56, bottom - TOP_H - 20);
    }
    for (int i = 0; i < v->buttons; i++) {
        uint32_t b = !i && strcmp(v->button[i], "Cancel") && strcmp(v->button[i], "Close") ? darker(GREEN, 75) : darker(BLUE, 80);
        player_button(v, PLAYER_BUTTON + i, w, h, b, v->button[i], v->page == PLAYER_END ? 40 : 32, pressed);
    }
}

// One more place that changed. (Many at once: the last one grows to hold the rest.)
static void add_change(UiRect* changed, int* n, UiRect r) {
    if (*n < UI_CHANGED) {
        changed[(*n)++] = r;
        return;
    }
    UiRect* u = &changed[UI_CHANGED - 1];
    int x1 = u->x + u->w, y1 = u->y + u->h;
    if (r.x + r.w > x1) x1 = r.x + r.w;
    if (r.y + r.h > y1) y1 = r.y + r.h;
    if (r.x < u->x) u->x = r.x;
    if (r.y < u->y) u->y = r.y;
    u->w = x1 - u->x;
    u->h = y1 - u->y;
}

int ui_draw_player(uint8_t* canvas, int w, int h, const PlayerView* v, int pressed, int fresh, UiRect* changed) {
    static uint32_t page_was, field_was[PLAYER_FIELDS], key_was[PLAYER_KEYS], tool_was[TOOLS], part_was[PARTS];
    uint32_t page = 2166136261u, field[PLAYER_FIELDS], keys[PLAYER_KEYS], tool[TOOLS], part[PARTS] = { 0 };
#define MIX(to, x) (to) = ((to) ^ (uint32_t)(x)) * 16777619u
#define MIX_STR(to, x) do { for (const char* s_ = (x); *s_; s_++) MIX(to, (unsigned char)*s_); MIX(to, 256); } while (0)
    int off = v->sent * 2 + v->offline;
    int in_part = (pressed >= PLAYER_KEY && pressed < PLAYER_QUIP) || // (keys, lines, tools and parts: below)
                  (v->page == PLAYER_DRAW && pressed >= PLAYER_IDEA && pressed <= PLAYER_CANVAS);
    for (int i = 0, id; (id = part_id(v, i)) >= 0; i++) in_part |= pressed == id;
    MIX(page, v->page);
    MIX(page, off);
    MIX(page, v->bad * 2 + v->quip);
    MIX(page, v->idea * 8 + v->quoting * 4 + v->quote);
    MIX(page, g_theme);
    MIX(page, in_part ? -1 : pressed);
    MIX_STR(page, v->name);
    MIX_STR(page, v->avatar);
    MIX_STR(page, v->note);
    for (int k = 0; k < UI_PAD_FONTS; k++) MIX(page, g_pad_fonts_on[k] ? (uintptr_t)g_pad_fonts[k].data : 0);
    if (typing(v)) {
        MIX(page, v->fields);
        MIX_STR(page, v->heading);
        MIX_STR(page, v->prompt);
        MIX_STR(page, v->hint);
    } else if (v->page == PLAYER_DRAW) {
        MIX_STR(page, v->prompt);
    } else if (v->page == PLAYER_VOTE) {
        MIX(page, v->choices * 16 + v->chosen);
        MIX_STR(page, v->prompt);
    } else if (v->page == PLAYER_SHIRT) {
        MIX(page, (v->drawings > 1) * 2 + (v->slogans > 1)); // (is there anything to turn?)
    } else {
        MIX_STR(page, v->message);
        for (int i = 0; i < v->avatars; i++) {
            MIX_STR(page, v->avatar_name[i]);
            MIX(page, v->avatar_free[i]);
        }
    }
    for (int i = 0; i < v->buttons; i++) MIX_STR(page, v->button[i]);
    for (int i = 0; i < PLAYER_FIELDS; i++) {
        field[i] = 2166136261u;
        MIX(field[i], (v->field == i) * 1024 + v->max_len);
        MIX_STR(field[i], v->text[i]);
    }
    for (int i = 0; i < PLAYER_KEYS; i++) {
        PlayerKey k = player_key(v, i);
        keys[i] = 2166136261u;
        MIX(keys[i], k.c);
        MIX(keys[i], pressed == PLAYER_KEY + i);
        if (k.c == PLAYER_K_SHIFT) MIX(keys[i], v->shift);
        if (k.c == PLAYER_K_SYMBOLS) MIX(keys[i], v->symbols);
        if (k.c == PLAYER_K_OK) MIX_STR(keys[i], player_ok_label(v));
    }
    for (int i = 0, id; (id = part_id(v, i)) >= 0; i++) {
        int k = id == PART_SHIRT ? 0 : id - PLAYER_CHOICE; // (whose words these are)
        part[i] = 2166136261u;
        MIX(part[i], pressed == id);
        if (id == PLAYER_SUBMIT) MIX(part[i], v->drawings && v->slogans);
        if (id == PART_WHICH) MIX(part[i], v->drawing_at * 65536 + v->drawings);
        if (id == PART_WHICH + 1) MIX(part[i], v->slogan_at * 65536 + v->slogans);
        if (k < 0 || k >= PLAYER_CHOICES) continue;
        const Doodle* d = v->shirts ? doodle_at(v->shirt[k].drawing) : NULL;
        MIX_STR(part[i], v->choice[k]);
        MIX(part[i], v->shirts ? v->shirt[k].rgb + 1 : 0);
        MIX(part[i], d ? d->serial : 0);
        MIX(part[i], d ? d->lines + 1 : 0);
    }
    for (int i = 0; v->page == PLAYER_DRAW && i < TOOLS; i++) {
        int id = tool_id(i), width = id >= PLAYER_WIDTH && id < PLAYER_WIDTH + PLAYER_WIDTHS;
        const Doodle* d = doodle_at(v->canvas);
        tool[i] = 2166136261u;
        MIX(tool[i], pressed == id);
        if (id >= PLAYER_UNDO) MIX(tool[i], d && d->lines);
        else MIX(tool[i], id == PLAYER_PEN + v->pen || id == PLAYER_WIDTH + v->width || id == PLAYER_PAPER + v->paper);
        if (width) MIX(tool[i], d ? d->w * 65536 + d->h : 0);
        if (width) MIX(tool[i], v->pen * 256 + v->paper);
    }
#undef MIX_STR
#undef MIX
    uint8_t* saved = C;
    int sw = CW, sh = CH, ssprite = g_sprite, n = 0;
    C = canvas;
    CW = w;
    CH = h;
    if (fresh || page != page_was) {
        g_sprite = 1;
        memset(canvas, 0, (size_t)w * h * 4);
        draw_page(v, w, h, pressed);
        n = -1;
    }
    g_sprite = 1;
    for (int i = 0, id, r[4]; n >= 0 && (id = part_id(v, i)) >= 0; i++) {
        if (part[i] == part_was[i] || !part_rect(v, id, w, h, r)) continue;
        if (id < PLAYER_CHOICE || (id >= PLAYER_CHOICE + PLAYER_CHOICES && id < PLAYER_IDS)) r[2] += 3, r[3] += 4; // (a button's shadow)
        for (int y = r[1]; y < r[1] + r[3]; y++) memset(canvas + ((size_t)y * w + r[0]) * 4, 0, (size_t)r[2] * 4);
        draw_part(v, id, w, h, pressed);
        for (int y = r[1]; y < r[1] + r[3]; y++) {
            uint8_t* p = canvas + ((size_t)y * w + r[0]) * 4;
            for (int x = 0; x < r[2]; x++, p += 4)
                if (p[3] != 255) for (int k = 0; k < 3; k++) p[k] = (uint8_t)(p[k] * p[3] / 255);
        }
        add_change(changed, &n, (UiRect){ r[0], r[1], r[2], r[3] });
    }
    if (n >= 0 && typing(v)) {
        g_sprite = 0;
        for (int i = 0; i < PLAYER_FIELDS + PLAYER_KEYS; i++) {
            int is_key = i >= PLAYER_FIELDS, k = i - PLAYER_FIELDS, r[4];
            if (is_key ? keys[k] == key_was[k] : field[i] == field_was[i]) continue;
            if (!player_rect(v, is_key ? PLAYER_KEY + k : PLAYER_FIELD + i, w, h, r)) continue;
            if (is_key) draw_key(v, k, w, h, pressed);
            else draw_field(v, i, w, h);
            add_change(changed, &n, (UiRect){ r[0], r[1], r[2], r[3] });
        }
    } else if (n >= 0 && v->page == PLAYER_DRAW) {
        g_sprite = 0;
        UiRect at;
        if (draw_canvas(v, w, h, 0, &at)) add_change(changed, &n, at);
        for (int i = 0; i < TOOLS; i++) {
            int r[4];
            if (tool[i] == tool_was[i] || !player_rect(v, tool_id(i), w, h, r)) continue;
            draw_tool(v, tool_id(i), w, h, pressed);
            add_change(changed, &n, (UiRect){ r[0], r[1], r[2] + 3, r[3] + 4 });
        }
    }
    page_was = page;
    memcpy(part_was, part, sizeof(part));
    memcpy(field_was, field, sizeof(field));
    memcpy(key_was, keys, sizeof(keys));
    if (v->page == PLAYER_DRAW) memcpy(tool_was, tool, sizeof(tool));
    C = saved;
    CW = sw;
    CH = sh;
    g_sprite = ssprite;
    return n;
}
