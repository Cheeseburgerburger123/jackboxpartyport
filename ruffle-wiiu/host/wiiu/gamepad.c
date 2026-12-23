// The GamePad's own screen while a Jackbox game runs (gamepad.h): the game's art under buttons for its settings.
//
// Settings go through the game's own SettingsManager (rw_core_setting), so a change is saved and the game hears of it
// as it would from its own settings menu.
//
// The art for the game being played (a game of a pack, or "menu" for the pack's own menu), from a "gamepad" folder
// next to the game's .swf:
//
//     gamepad/<game>_logo.png (or .jpg)   the logo at the top, e.g. gamepad/quiplash3_logo.png
//     gamepad/<game>_font.ttf (or .otf)   the lettering, e.g. gamepad/quiplash3_font.ttf
//     gamepad/<game>_font_big.ttf         the title and the room code (else the lettering's)
//     gamepad/<game>_font_button.ttf      the buttons' labels (else the lettering's)
//
// and a background video: the one the game itself opens with "lobby" in its name. gamepad.txt next to the .swf can
// name others, one section per game:
//
//     [quiplash3]
//     video = games/quiplash3/<wherever it is>/quiplash3_bg_lobby.flv
//     logo = gamepad/quiplash3_logo.png
//     font = gamepad/quiplash3_font.ttf
//     font_big = gamepad/quiplash3_font_big.ttf
//     font_button = gamepad/quiplash3_font_button.ttf
//     title = Quiplash 3
//
// (Nothing is searched for: walking the game's folders on the SD card held up the game's own file reads by seconds.)
//
// The video is decoded by the console's H.264 decoder like the game's, at half size and 15 pictures a second, and
// only while the game can spare it: memory (the decoder takes ~13 MB of the heap) and time (the game's logic under
// 18 ms a frame). Otherwise the screen shows whatever video the game itself is playing, or the last picture.
//
// Once the game has made its room, the switches (which it has sent to Jackbox's server by then and can't change)
// make way for the room code and a QR code that opens jackbox.tv.
//
// "Use GamePad as controller" makes the GamePad one of the players (player.c): its pages take the screen until Menu is
// pressed, and come back by themselves (with a short rumble) when the game wants something from the player.
#include "gamepad.h"
#include "gfx_gx2.h"
#include "player.h"
#include "ui.h"
#include "../rw_core.h"
#include "qrcodegen.h"
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <ctype.h>
#include <dirent.h>
#include <malloc.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS
#include "stb_image.h"

#define SD "fs:/vol/external01"
#define PW 854
#define PH 480
#define LOGO_MAX_W 540
#define LOGO_MAX_H 126

static void logf_pad(int level, const char* fmt, ...) {
    char m[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof(m), fmt, ap);
    va_end(ap);
    plat_log(level, m);
}

static uint32_t ms_since(OSTime t) {
    return (uint32_t)OSTicksToMilliseconds(OSGetSystemTime() - t);
}

// ---------------------------------------------------------------- state

static int g_on;
static int g_jackbox;     // the game has Jackbox settings
static int g_mirror = 1;  // the GamePad shows the game (until settings are found, or when chosen)
static int g_chose_mirror;
static char g_folder[300]; // the game's folder (SD path, no slash at the end)
static char g_title[64];   // the game's name (the pack's, until one of its games starts)
static uint8_t* g_canvas;
static uint32_t g_drawn_key; // what the canvas holds (the look of the GamePad's own pages, or PLAYER_DRAWN)
#define PLAYER_DRAWN 1u
static int g_overlay_shown;

static const char* const VOL_NAME[UI_PAD_VOLS] = { "Volume", "VolumeMusic", "VolumeSfx", "VolumeHost" };
static const char* const VOL_LABEL[UI_PAD_VOLS] = { "Volume", "Music", "Effects", "Host" };
static const char* const SW_NAME[UI_PAD_SWITCHES] = { "FamilyFriendly", "ExtendedTimers", "HideRoomCode", "AudienceOn",
                                                      "Subtitles" };
static const char* const SW_LABEL[UI_PAD_SWITCHES] = { "Family friendly", "Extended timers", "Hide room code", "Audience",
                                                       "Subtitles" };
static int g_vol[UI_PAD_VOLS], g_sw[UI_PAD_SWITCHES];
static OSTime g_polled;
static int g_polls;

static int g_settings;      // the settings page is open (else the main page)
static int g_only_master;   // the game applies only the main volume (Drawful 2: its others are never used)
static int g_can_start;     // "Start Game with Controller" is on and the room is in its lobby: a Start button (A)
static int g_room_tv;       // the hidden code was shown on the TV too (Space): Space again hides it there
static int g_room_keep;     // "Don't auto hide": a shown code stays
static char g_phase[40];    // what the room's phones show ("" or "lobby": the game is in its lobby)
static uint32_t g_picker_serial = 0xffffffffu;
static char g_picker[64];   // the game the pack's picker shows, or ""
static uint32_t g_key_up;   // a key tapped for the game, let go at g_key_at + 120 ms (0: none)
static OSTime g_key_at;
// Things done for the game one after another (a key, then a setting that depends on what the key did): a key is
// held 120 ms and the next waits 100 ms more, so the game has seen each before the next.
typedef struct { uint32_t key; int sw; const char* val; } PadAction; // key, or switch sw set to val
static PadAction g_actions[6];
static int g_actions_n;

static int g_touching, g_touch_ours, g_press_start = -1, g_pressed = -1;
static int g_press_x, g_press_y; // where the finger went down
static OSTime g_press_at;
static int g_repeating;          // Delete held down: it repeats, and letting go of it does nothing more
static OSTime g_repeat_at;
static int g_tapped = -1;        // a key let go of, shown pressed a moment longer
static OSTime g_tapped_at;

// The GamePad as a player.
#define NAME_FILE SD "/wiiu/apps/flashplayeremu/player.txt"
static int g_play;               // its page shows (else the GamePad's own, or the game)
static uint32_t g_play_turn;     // player_turn() when that was last looked at
static char g_play_name[40];     // the name joined with, kept in NAME_FILE
static uint32_t g_press_page;    // page_now() and the button's label when the finger went down
static char g_press_label[40];
static struct { uint32_t frames, readings, taps, quick, lines; float page_ms, key_ms, pen_ms; } g_play_stats;
// Drawing: the finger went down on the page's drawing (on), and its last reading, which waits for the next one.
static struct { int on, n, slip; float x, y, step; } g_pen;
static const char* g_toast;
static OSTime g_toast_at;

// The game being played (from the files it opens) and its art.
static uint32_t g_hint_serial = 0xffffffffu;
static char g_game[64];
static uint8_t* g_logo;
static int g_logo_w, g_logo_h;
static char g_video[400];     // the background video playing (a host path)
static int g_video_from_config;
static char g_menu_video[400]; // the background outside a game's lobby (the picker), or ""
static uint32_t g_video_serial_base; // the game's lobby videos are those opened since it started
static int g_lobby;           // this game has opened its lobby video (so its own videos are worth showing)
static unsigned char* g_font[UI_PAD_FONTS]; // the game's font files (by UI_PAD_FONT_*), or NULL
static char g_room[16];        // the room's code, "" before there is one
static OSTime g_room_polled;
static uint8_t g_qr[177 * 177];
static int g_qr_size;
static OSTime g_room_shown;    // a hidden code was tapped: shown for a while

// ---------------------------------------------------------------- art: found by a thread of its own

typedef struct {
    char folder[300], game[64];
    char video[400], title[64];
    uint8_t* logo;
    int logo_w, logo_h;
    unsigned char* font[UI_PAD_FONTS];
} ArtJob;

static const char* const FONT_KEYS[UI_PAD_FONTS] = { "font", "font_big", "font_button" };

static void set_fonts(void) {
    for (int k = 0; k < UI_PAD_FONTS; k++) ui_set_pad_font_kind(k, g_font[k]);
}

static void free_fonts(unsigned char** f) {
    for (int k = 0; k < UI_PAD_FONTS; k++) {
        free(f[k]);
        f[k] = NULL;
    }
}

static ArtJob g_job;

// A still background picture (gamepad/<name>_bg.png or .jpg, for a game with no background video), loaded by the
// art thread and shrunk to about the GamePad's size.
static char g_image[400];               // the picture wanted (a host path), or ""
static void free_image(void);
static uint32_t g_image_tex, g_image_serial;
static char g_img_path[400];            // the art thread's job: in
static uint8_t* g_img_px;               // and out (RGBA8)
static int g_img_w, g_img_h;
static volatile int g_img_state;        // 0 idle, 1 asked, 2 done
static volatile int g_job_state; // 0 idle, 1 asked, 2 done (main takes the result)
static uint32_t g_job_for;       // the hint serial it was asked for
static OSThread g_art_thread __attribute__((aligned(16)));
static uint8_t g_art_stack[128 * 1024] __attribute__((aligned(16)));
static int g_art_started;

static int ends_with(const char* s, const char* ext) {
    size_t n = strlen(s), e = strlen(ext);
    return n >= e && !strcasecmp(s + n - e, ext);
}

static int has_word(const char* s, const char* w) {
    size_t n = strlen(w);
    for (; *s; s++)
        if (!strncasecmp(s, w, n)) return 1;
    return 0;
}

static void trim(char* s) {
    char* p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
}

// gamepad.txt's lines for this game (section "menu" for the pack's menu).
static void read_config(ArtJob* j, char* logo, size_t logo_n, char (*font)[400]) {
    char path[400];
    snprintf(path, sizeof(path), "%s/gamepad.txt", j->folder);
    FILE* f = fopen(path, "r");
    if (!f) return;
    const char* want = j->game[0] ? j->game : "menu";
    char line[512];
    int in = 0;
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            char* end = strchr(line, ']');
            if (end) *end = 0;
            trim(line + 1);
            in = !strcasecmp(line + 1, want);
            continue;
        }
        char* eq = strchr(line, '=');
        if (!in || !eq) continue;
        *eq = 0;
        char* key = line;
        char* val = eq + 1;
        trim(key);
        trim(val);
        if (!strcasecmp(key, "video")) snprintf(j->video, sizeof(j->video), "%s", val);
        else if (!strcasecmp(key, "logo")) snprintf(logo, logo_n, "%s", val);
        for (int k = 0; k < UI_PAD_FONTS; k++)
            if (!strcasecmp(key, FONT_KEYS[k])) snprintf(font[k], 400, "%s", val);
        else if (!strcasecmp(key, "title")) snprintf(j->title, sizeof(j->title), "%s", val);
    }
    fclose(f);
}

// Shrunk to fit LOGO_MAX_W x LOGO_MAX_H (averaging, by alpha).
static uint8_t* fit_logo(uint8_t* px, int w, int h, int* ow, int* oh) {
    float s = fminf((float)LOGO_MAX_W / (float)w, (float)LOGO_MAX_H / (float)h);
    if (s >= 1.0f) {
        *ow = w;
        *oh = h;
        return px;
    }
    int dw = (int)((float)w * s), dh = (int)((float)h * s);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    uint8_t* out = (uint8_t*)malloc((size_t)dw * dh * 4);
    if (!out) return NULL;
    for (int y = 0; y < dh; y++) {
        int y0 = y * h / dh, y1 = (y + 1) * h / dh;
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < dw; x++) {
            int x0 = x * w / dw, x1 = (x + 1) * w / dw;
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    const uint8_t* p = px + ((size_t)yy * w + xx) * 4;
                    r += p[0] * p[3];
                    g += p[1] * p[3];
                    b += p[2] * p[3];
                    a += p[3];
                    n++;
                }
            uint8_t* o = out + ((size_t)y * dw + x) * 4;
            o[0] = (uint8_t)(a ? r / a : 0);
            o[1] = (uint8_t)(a ? g / a : 0);
            o[2] = (uint8_t)(a ? b / a : 0);
            o[3] = (uint8_t)(a / n);
        }
    }
    *ow = dw;
    *oh = dh;
    return out;
}

static int exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// gamepad/<name>_bg.png (or .jpg) into out as a host path, if it's there; 0 if not.
static int game_image(const char* name, char* out, size_t n) {
    static const char* const ENDS[] = { "_bg.png", "_bg.jpg", NULL };
    for (int i = 0; ENDS[i]; i++) {
        snprintf(out, n, "%s/gamepad/%s%s", g_folder, name, ENDS[i]);
        if (exists(out)) return 1;
    }
    out[0] = 0;
    return 0;
}

// The picture at path, shrunk (by averaging) until it no more than covers 854 x 480; NULL if it can't be loaded.
static uint8_t* load_bg_image(const char* path, int* ow, int* oh) {
    int w = 0, h = 0, n = 0;
    uint8_t* px = stbi_load(path, &w, &h, &n, 4);
    if (!px) {
        logf_pad(1, "GamePad: couldn't load the background %s (%s)", path, stbi_failure_reason());
        return NULL;
    }
    float s = fmaxf((float)PW / (float)w, (float)PH / (float)h);
    if (s >= 1.0f) {
        *ow = w;
        *oh = h;
        return px;
    }
    int dw = (int)((float)w * s + 0.5f), dh = (int)((float)h * s + 0.5f);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    uint8_t* out = (uint8_t*)malloc((size_t)dw * dh * 4);
    if (out) {
        for (int y = 0; y < dh; y++) {
            int y0 = y * h / dh, y1 = (y + 1) * h / dh;
            if (y1 <= y0) y1 = y0 + 1;
            for (int x = 0; x < dw; x++) {
                int x0 = x * w / dw, x1 = (x + 1) * w / dw;
                if (x1 <= x0) x1 = x0 + 1;
                uint32_t sum[4] = { 0, 0, 0, 0 }, cnt = 0;
                for (int yy = y0; yy < y1; yy++)
                    for (int xx = x0; xx < x1; xx++, cnt++)
                        for (int c = 0; c < 4; c++) sum[c] += px[((size_t)yy * w + xx) * 4 + c];
                for (int c = 0; c < 4; c++) out[((size_t)y * dw + x) * 4 + c] = (uint8_t)(sum[c] / cnt);
            }
        }
    }
    stbi_image_free(px);
    if (!out) return NULL;
    *ow = dw;
    *oh = dh;
    return out;
}

// gamepad/<name>_video.flv (a game's background loop, or "menu"'s) into out as a host path, if it's there; 0 if not.
static int game_video(const char* name, char* out, size_t n) {
    snprintf(out, n, "%s/gamepad/%s_video.flv", g_folder, name);
    if (exists(out)) return 1;
    out[0] = 0;
    return 0;
}

// The first of gamepad/<name><ends[i]> that exists, into out (from the game's folder); 0 if none.
static int default_file(const ArtJob* j, const char* const* ends, char* out, size_t n) {
    for (int i = 0; ends[i]; i++) {
        char full[700];
        snprintf(out, n, "gamepad/%s%s", j->game[0] ? j->game : "menu", ends[i]);
        snprintf(full, sizeof(full), "%s/%s", j->folder, out);
        if (exists(full)) return 1;
    }
    out[0] = 0;
    return 0;
}

static unsigned char* read_file(const char* path, uint32_t max) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char* data = n > 0 && (uint32_t)n <= max ? (unsigned char*)malloc((size_t)n) : NULL;
    if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        data = NULL;
    }
    fclose(f);
    return data;
}

static void find_art(ArtJob* j) {
    char logo[400] = "", font[UI_PAD_FONTS][400] = { "" };
    j->video[0] = 0;
    j->title[0] = 0;
    j->logo = NULL;
    for (int k = 0; k < UI_PAD_FONTS; k++) j->font[k] = NULL;
    read_config(j, logo, sizeof(logo), font);
    static const char* const LOGO_ENDS[] = { "_logo.png", "_logo.jpg", NULL };
    static const char* const FONT_ENDS[UI_PAD_FONTS][3] = {
        { "_font.ttf", "_font.otf", NULL },
        { "_font_big.ttf", "_font_big.otf", NULL },
        { "_font_button.ttf", "_font_button.otf", NULL },
    };
    if (!logo[0]) default_file(j, LOGO_ENDS, logo, sizeof(logo));
    for (int k = 0; k < UI_PAD_FONTS; k++)
        if (!font[k][0]) default_file(j, FONT_ENDS[k], font[k], sizeof(font[k]));
    if (logo[0]) {
        char full[700];
        snprintf(full, sizeof(full), "%s/%s", j->folder, logo);
        int w = 0, h = 0, n = 0;
        uint8_t* px = stbi_load(full, &w, &h, &n, 4);
        if (px) {
            uint8_t* fit = fit_logo(px, w, h, &j->logo_w, &j->logo_h);
            if (fit != px) stbi_image_free(px);
            j->logo = fit;
            logf_pad(2, "GamePad: logo %s (%dx%d)", logo, w, h);
        } else {
            logf_pad(1, "GamePad: couldn't load the logo %s (%s)", logo, stbi_failure_reason());
        }
    }
    for (int k = 0; k < UI_PAD_FONTS; k++) {
        if (!font[k][0]) continue;
        char full[700];
        snprintf(full, sizeof(full), "%s/%s", j->folder, font[k]);
        j->font[k] = read_file(full, 16u << 20);
        logf_pad(j->font[k] ? 2 : 1, j->font[k] ? "GamePad: font %s" : "GamePad: couldn't load the font %s", font[k]);
    }
}

static int art_main(int argc, const char** argv) {
    (void)argc;
    (void)argv;
    for (;;) {
        if (g_img_state == 1) {
            g_img_px = load_bg_image(g_img_path, &g_img_w, &g_img_h);
            if (g_img_px) logf_pad(2, "GamePad: background picture %s (%dx%d)", g_img_path, g_img_w, g_img_h);
            __sync_synchronize();
            g_img_state = 2;
            continue;
        }
        if (g_job_state != 1) {
            OSSleepTicks(OSMillisecondsToTicks(50));
            continue;
        }
        find_art(&g_job);
        __sync_synchronize();
        g_job_state = 2;
    }
    return 0;
}

static int start_art_thread(void) {
    if (!g_art_started) {
        if (!OSCreateThread(&g_art_thread, art_main, 0, NULL, g_art_stack + sizeof(g_art_stack), sizeof(g_art_stack), 25,
                            OS_THREAD_ATTRIB_AFFINITY_CPU0 | OS_THREAD_ATTRIB_DETACHED))
            return 0;
        OSResumeThread(&g_art_thread);
        g_art_started = 1;
    }
    return 1;
}

static void ask_art(void) {
    if (!start_art_thread()) return;
    snprintf(g_job.folder, sizeof(g_job.folder), "%s", g_folder);
    snprintf(g_job.game, sizeof(g_job.game), "%s", g_game);
    g_job_for = g_hint_serial;
    __sync_synchronize();
    g_job_state = 1;
}

// ---------------------------------------------------------------- the background video (FLV, H.264)

typedef struct {
    FILE* f;
    long data_at;
    int w, h, level, length_size;
    uint8_t sets[1024];
    uint32_t sets_len;
    uint32_t dec, tex, tex_serial;
    int has_picture;
    uint8_t* buf;
    uint32_t buf_cap, len, ts, last_ts, loop_ts;
    int key, have, need_key, broken, empty_loops;
    uint8_t* annex;
    uint32_t annex_cap;
    OSTime clock0;
    int clock_set;
    uint32_t decoded;
    // when it may run
    OSTime allowed_since, denied_since, retry_at;
    int allowed;
    int small; // at most 480x272: cheap enough to play while the game is busy, and shown at full size
} Flv;

static Flv g_v;

static uint32_t be(const uint8_t* p, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v = v << 8 | p[i];
    return v;
}

static int grow(uint8_t** buf, uint32_t* cap, uint32_t need) {
    if (need <= *cap) return 1;
    uint32_t n = (need + 65535) & ~65535u;
    uint8_t* b = (uint8_t*)realloc(*buf, n);
    if (!b) return 0;
    *buf = b;
    *cap = n;
    return 1;
}

static void parse_config(Flv* v, const uint8_t* c, uint32_t n) {
    if (n < 7) return;
    v->level = c[3];
    v->length_size = (c[4] & 3) + 1;
    uint32_t at = 5, len = 0;
    v->sets_len = 0;
    for (int kind = 0; kind < 2; kind++) {
        if (at >= n) return;
        int count = kind ? c[at] : (c[at] & 31);
        at++;
        for (int i = 0; i < count && at + 2 <= n; i++) {
            len = be(c + at, 2);
            at += 2;
            if (at + len > n || v->sets_len + len + 4 > sizeof(v->sets)) return;
            memcpy(v->sets + v->sets_len, "\0\0\0\1", 4);
            memcpy(v->sets + v->sets_len + 4, c + at, len);
            v->sets_len += len + 4;
            at += len;
        }
    }
}

static double meta_number(const uint8_t* d, uint32_t n, const char* key) {
    size_t k = strlen(key);
    for (uint32_t i = 0; i + 2 + k + 9 <= n; i++) {
        if (be(d + i, 2) == k && !memcmp(d + i + 2, key, k) && d[i + 2 + k] == 0) {
            uint64_t bits = (uint64_t)be(d + i + 3 + k, 4) << 32 | be(d + i + 7 + k, 4);
            double v;
            memcpy(&v, &bits, sizeof(v));
            return v;
        }
    }
    return 0;
}

static void flv_close(Flv* v) {
    if (v->dec) gfx_h264_close(v->dec);
    if (v->tex) gfx_tex_free(v->tex);
    if (v->f) fclose(v->f);
    free(v->buf);
    free(v->annex);
    memset(v, 0, sizeof(*v));
}

// Opens the file and reads its size and H.264 setup (no decoder yet).
static int flv_open(Flv* v, const char* path) {
    memset(v, 0, sizeof(*v));
    v->f = fopen(path, "rb");
    if (!v->f) {
        logf_pad(1, "GamePad: couldn't open the background video %s", path);
        return 0;
    }
    uint8_t h[11];
    if (fread(h, 1, 9, v->f) != 9 || memcmp(h, "FLV", 3)) {
        logf_pad(1, "GamePad: %s isn't an FLV video", path);
        flv_close(v);
        return 0;
    }
    v->data_at = (long)be(h + 5, 4) + 4;
    fseek(v->f, v->data_at, SEEK_SET);
    for (int i = 0; i < 64 && !v->sets_len; i++) {
        if (fread(h, 1, 11, v->f) != 11) break;
        uint32_t size = be(h + 1, 3);
        if (size > (8u << 20) || !grow(&v->buf, &v->buf_cap, size)) break;
        if (fread(v->buf, 1, size, v->f) != size) break;
        fseek(v->f, 4, SEEK_CUR);
        if (h[0] == 18) {
            v->w = (int)meta_number(v->buf, size, "width");
            v->h = (int)meta_number(v->buf, size, "height");
        } else if (h[0] == 9 && size > 5 && (v->buf[0] & 15) == 7 && v->buf[1] == 0) {
            parse_config(v, v->buf + 5, size - 5);
        }
    }
    if (!v->sets_len || v->w <= 0 || v->h <= 0 || v->w > 1920 || v->h > 1088) {
        logf_pad(1, "GamePad: %s: no H.264 video found (or no size: %dx%d)", path, v->w, v->h);
        flv_close(v);
        return 0;
    }
    fseek(v->f, v->data_at, SEEK_SET);
    v->need_key = 1;
    v->small = v->w * v->h <= 480 * 272;
    logf_pad(2, "GamePad: background video %dx%d%s", v->w, v->h, v->small ? " (small: plays even while the game is busy)" : "");
    return 1;
}

// The next picture's tag into v->buf (from the start again at the end).
static int flv_next(Flv* v) {
    uint8_t h[11];
    for (int guard = 0; guard < 100000; guard++) {
        if (fread(h, 1, 11, v->f) != 11) {
            if (++v->empty_loops > 2) { // a whole pass without a picture
                v->broken = 1;
                return 0;
            }
            clearerr(v->f);
            fseek(v->f, v->data_at, SEEK_SET);
            v->loop_ts = v->last_ts + 33;
            continue;
        }
        uint32_t size = be(h + 1, 3), ts = be(h + 4, 3) | (uint32_t)h[7] << 24;
        if (size > (8u << 20) || !grow(&v->buf, &v->buf_cap, size) || fread(v->buf, 1, size, v->f) != size) {
            v->broken = 1;
            return 0;
        }
        fseek(v->f, 4, SEEK_CUR);
        if (h[0] != 9 || size < 6 || (v->buf[0] & 15) != 7) continue;
        if (v->buf[1] == 0) {
            parse_config(v, v->buf + 5, size - 5);
            continue;
        }
        if (v->buf[1] != 1) continue;
        v->key = (v->buf[0] >> 4) == 1;
        if (v->need_key && !v->key) continue;
        v->need_key = 0;
        v->empty_loops = 0;
        v->len = size;
        v->ts = ts + v->loop_ts;
        v->last_ts = v->ts;
        v->have = 1;
        return 1;
    }
    return 0;
}

static void flv_decode(Flv* v, int convert) {
    uint32_t need = v->len + v->sets_len + 64;
    if (!grow(&v->annex, &v->annex_cap, need)) return;
    uint32_t n = 0;
    if (v->key) {
        memcpy(v->annex, v->sets, v->sets_len);
        n = v->sets_len;
    }
    uint32_t at = 5;
    while (v->length_size && at + (uint32_t)v->length_size <= v->len) {
        uint32_t l = be(v->buf + at, v->length_size);
        at += (uint32_t)v->length_size;
        if (at + l > v->len) break;
        memcpy(v->annex + n, "\0\0\0\1", 4);
        memcpy(v->annex + n + 4, v->buf + at, l);
        n += l + 4;
        at += l;
    }
    if (gfx_h264_decode_ex(v->dec, convert ? v->tex : 0, v->annex, n, !v->small) && convert) v->has_picture = 1;
    v->decoded++;
}

static void flv_stop_decoder(Flv* v, const char* why) {
    if (!v->dec) return;
    gfx_h264_close(v->dec);
    v->dec = 0;
    v->have = 0;
    v->need_key = 1;
    v->clock_set = 0;
    logf_pad(2, "GamePad: background video paused (%s)", why);
}

static void video_step(float logic_ms) {
    Flv* v = &g_v;
    if (!v->f || v->broken) return;
    OSTime now = OSGetSystemTime();
    // (a small video costs a few ms a second: it may play beside a busy game, as on a pack's picker)
    const char* why = logic_ms > (v->small ? 90.0f : 18.0f) ? "the game is busy" : gfx_gpu_short_recent() ? "GPU memory is short"
                    : gfx_gx2_heap_tight() ? "memory is short" : NULL;
    int allowed = why == NULL;
    if (allowed != v->allowed) {
        v->allowed = allowed;
        if (allowed) v->allowed_since = now;
        else v->denied_since = now;
    }
    if (v->dec && !allowed && ms_since(v->denied_since) > 1500) {
        flv_stop_decoder(v, why);
        v->retry_at = now + OSMillisecondsToTicks(20000);
    }
    if (!v->dec) {
        if (!allowed || ms_since(v->allowed_since) < 3000 || (int64_t)(now - v->retry_at) < 0) return;
        // Room for the decoder and plenty left for the game (it was opened when that's so: a failed malloc costs nothing).
        void* probe = malloc(32u << 20);
        if (!probe) {
            v->retry_at = now + OSMillisecondsToTicks(30000);
            return;
        }
        free(probe);
        v->dec = gfx_h264_open((uint32_t)v->w | (uint32_t)(v->level & 0xffff) << 16, (uint32_t)v->h);
        if (!v->dec) {
            v->retry_at = now + OSMillisecondsToTicks(30000);
            return;
        }
        if (!v->tex) {
            int d = v->small ? 1 : 2;
            v->tex = gfx_tex_create((uint32_t)(v->w / d), (uint32_t)(v->h / d), NULL, 0);
            v->tex_serial = gfx_tex_serial(v->tex);
        }
        v->need_key = 1;
        v->have = 0;
        v->clock_set = 0;
    }
    if (!v->have && !flv_next(v)) return;
    if (!v->clock_set) {
        v->clock0 = now - OSMillisecondsToTicks(v->ts);
        v->clock_set = 1;
    }
    uint32_t elapsed = (uint32_t)OSTicksToMilliseconds(now - v->clock0);
    if (elapsed + 2 < v->ts) return; // not yet
    if (elapsed > v->ts + 400) v->clock0 = now - OSMillisecondsToTicks(v->ts); // fell behind: carry on from here
    flv_decode(v, (v->decoded & 1) == 0); // (every other picture is shown: 15 a second is plenty behind buttons)
    v->have = 0;
}

static void choose_background(void) {
    Flv* v = &g_v;
    // (the game's own video only in its lobby and after: on the pack's menu it's the TV's tutorial video)
    uint32_t serial = 0, game = g_lobby ? gfx_h264_game_tex(1500, &serial) : 0;
    if (v->dec && v->has_picture) gfx_gx2_drc_bg(v->tex, v->tex_serial);
    else if (game) gfx_gx2_drc_bg(game, serial);
    else if (g_image_tex) gfx_gx2_drc_bg(g_image_tex, g_image_serial);
    else if (v->tex && v->has_picture) gfx_gx2_drc_bg(v->tex, v->tex_serial);
    else gfx_gx2_drc_bg(0, 0);
}

// ---------------------------------------------------------------- settings

static int read_setting(const char* name, int volume) {
    char out[64];
    if (rw_core_setting(name, NULL, out, sizeof(out)) < 0) return -1;
    if (volume) {
        double d = atof(out);
        int v = (int)(d * 10.0 + 0.5);
        return v < 0 ? 0 : v > 10 ? 10 : v;
    }
    if (!strcmp(out, "true")) return 1;
    if (!strcmp(out, "false")) return 0;
    return -1;
}

static void poll_settings(void) {
    int any = 0;
    for (int k = 0; k < UI_PAD_VOLS; k++) any |= (g_vol[k] = read_setting(VOL_NAME[k], 1)) >= 0;
    int hide_was = g_sw[2], hide_queued = 0;
    for (int i = 0; i < g_actions_n; i++) hide_queued |= g_actions[i].sw == 2;
    for (int k = 0; k < UI_PAD_SWITCHES; k++) {
        if (k == 2 && hide_queued) continue; // (ours, still to be set)
        any |= (g_sw[k] = read_setting(SW_NAME[k], 0)) >= 0;
    }
    // Hide room code changed in the game's own menu (opened with the code back as the game shows it): start over.
    if (hide_was >= 0 && g_sw[2] >= 0 && g_sw[2] != hide_was) g_room_tv = g_room_keep = 0;
    g_can_start = read_setting("GamepadStart", 0) == 1; // ("Start Game with Controller")
    if (g_only_master)
        for (int k = 1; k < UI_PAD_VOLS; k++) g_vol[k] = -1;
    g_polled = OSGetSystemTime();
    g_polls++;
    if (any && !g_jackbox) {
        g_jackbox = 1;
        logf_pad(2, "GamePad: the game has Jackbox settings: the GamePad shows them");
        if (!g_chose_mirror) {
            g_mirror = 0;
            gfx_gx2_drc_own(1);
        }
    }
}

static void queue_action(uint32_t key, int sw, const char* val) {
    if (g_actions_n >= (int)(sizeof(g_actions) / sizeof(g_actions[0]))) return;
    g_actions[g_actions_n].key = key;
    g_actions[g_actions_n].sw = sw;
    g_actions[g_actions_n].val = val;
    g_actions_n++;
}

// A key pressed for the game (after those before it) and let go a moment later.
static void tap_key(uint32_t code) {
    queue_action(code, -1, NULL);
}

static int in_lobby(void) {
    return g_room[0] && (!g_phase[0] || !strcmp(g_phase, "lobby"));
}

// The room code shown on the TV with Space (a tap on the GamePad) goes back to how the game shows it, so the TV and
// the GamePad agree before anything else changes it.
static void unreveal(void) {
    if (g_room_tv && in_lobby()) tap_key(' ');
    g_room_tv = g_room_keep = 0;
}

static void set_switch(int k, const char* val) {
    char out[64];
    if (rw_core_setting(SW_NAME[k], val, out, sizeof(out)) >= 0) logf_pad(2, "GamePad: %s set to %s", SW_NAME[k], out);
    g_sw[k] = read_setting(SW_NAME[k], 0);
}

static void actions_frame(void) {
    static OSTime done_at;
    if (g_key_up) {
        if (ms_since(g_key_at) < 120) return;
        rw_core_key(0, g_key_up);
        g_key_up = 0;
        done_at = OSGetSystemTime();
        return;
    }
    if (!g_actions_n || (done_at && ms_since(done_at) < 100)) return;
    PadAction a = g_actions[0];
    memmove(g_actions, g_actions + 1, (size_t)(--g_actions_n) * sizeof(PadAction));
    if (a.key) {
        rw_core_key(1, a.key);
        g_key_up = a.key;
        g_key_at = OSGetSystemTime();
    } else if (a.sw >= 0) {
        set_switch(a.sw, a.val);
        done_at = OSGetSystemTime();
    }
}

static float ms_between(OSTime from, OSTime to) {
    return (float)OSTicksToMicroseconds(to - from) / 1000.0f;
}

static void show_player(int on) {
    if (on && g_mirror) {
        g_mirror = 0;
        gfx_gx2_drc_own(1);
    }
    if (on) g_settings = g_chose_mirror = 0;
    g_play = on;
}

static void read_name(void) {
    FILE* f = fopen(NAME_FILE, "r");
    if (!f) return;
    if (fgets(g_play_name, sizeof(g_play_name), f)) trim(g_play_name);
    else g_play_name[0] = 0;
    fclose(f);
}

static void press(int id) {
    char v[32];
    if (id == PLAYER_MENU) {
        if (player_view()->page == PLAYER_NAME) player_stop(); // (not joined yet: it's "Back")
        show_player(0);
    } else if (id >= PLAYER_KEY && id < PLAYER_IDS) {
        player_press(id);
        if (player_view()->page == PLAYER_OFF) show_player(0); // (closed)
    } else if (id >= UI_PAD_VOL && id < UI_PAD_VOL + 2 * UI_PAD_VOLS) {
        int k = (id - UI_PAD_VOL) / 2, step = (id - UI_PAD_VOL) & 1 ? 1 : -1;
        if (g_vol[k] < 0) return;
        int to = g_vol[k] + step;
        if (to < 0 || to > 10) return;
        snprintf(v, sizeof(v), "%d.%d", to / 10, to % 10);
        char out[64];
        if (rw_core_setting(VOL_NAME[k], v, out, sizeof(out)) >= 0) logf_pad(2, "GamePad: %s set to %s", VOL_NAME[k], out);
        g_vol[k] = read_setting(VOL_NAME[k], 1);
    } else if (id >= UI_PAD_SW && id < UI_PAD_SW + UI_PAD_SWITCHES) {
        int k = id - UI_PAD_SW;
        if (g_sw[k] < 0) return;
        if (k == 2) { // Hide room code: the code shown with a tap is hidden first (then the game decides)
            unreveal();
            queue_action(0, k, g_sw[k] ? "false" : "true");
            g_sw[k] = !g_sw[k]; // (as it will be: a poll before then must not take it for a change on the TV)
        } else {
            set_switch(k, g_sw[k] ? "false" : "true");
        }
    } else if (id == UI_PAD_ROOM) {
        g_room_shown = OSGetSystemTime();
        g_room_keep = 0;
        if (!g_room_tv && in_lobby()) tap_key(' '); // (the game shows its code on the TV too, until Space again)
        g_room_tv = 1;
    } else if (id == UI_PAD_KEEP) {
        g_room_keep = !g_room_keep;
        g_room_shown = OSGetSystemTime(); // (unticked: hidden again a while from now)
    } else if (id == UI_PAD_SETTINGS) {
        g_settings = 1;
    } else if (id == UI_PAD_BACK) {
        g_settings = 0;
    } else if (id == UI_PAD_TV_SETTINGS) {
        g_settings = 0;
        unreveal(); // (its menu may change Hide room code: start from the game's own showing)
        tap_key(RW_KEY_TAB); // (the game's own settings menu: Tab opens it in a lobby)
    } else if (id == UI_PAD_START) {
        tap_key(RW_KEY_ENTER); // (A: the game starts when everyone's in)
    } else if (id == UI_PAD_CONTROLLER) {
        if (player_view()->page == PLAYER_OFF) {
            g_toast = !player_plays(g_game) ? "Only in Quiplash 3 and Tee K.O. so far!" : !g_room[0] ? "Wait for the room code first!" : NULL;
            g_toast_at = OSGetSystemTime();
            if (g_toast) return;
            if (!g_play_name[0]) read_name();
            player_open(g_room, g_play_name);
            g_play_turn = player_turn();
            memset(&g_play_stats, 0, sizeof(g_play_stats));
        }
        show_player(1);
    } else if (id == UI_PAD_SHOW_GAME) {
        g_mirror = 1;
        g_chose_mirror = 1;
        gfx_gx2_drc_own(0);
    } else if (id == UI_PAD_MENU) {
        g_mirror = 0;
        g_chose_mirror = 0;
        gfx_gx2_drc_own(1);
    }
}

// ---------------------------------------------------------------- the picture of buttons

static void fill_view(UiPad* p) {
    memset(p, 0, sizeof(*p));
    p->mirror = g_mirror;
    p->settings = g_settings;
    p->logo = g_logo;
    p->logo_w = g_logo_w;
    p->logo_h = g_logo_h;
    p->title = g_title;
    for (int k = 0; k < UI_PAD_VOLS; k++) {
        p->vol_label[k] = VOL_LABEL[k];
        p->vol[k] = g_vol[k];
    }
    for (int k = 0; k < UI_PAD_SWITCHES; k++) {
        p->sw_label[k] = SW_LABEL[k];
        p->sw[k] = g_sw[k];
    }
    p->pressed = g_pressed;
    p->controller = player_view()->page == PLAYER_OFF ? "Use GamePad as controller" : "Back to playing";
    p->toast = g_toast;
    p->room = g_room;
    p->room_hidden = g_sw[2] == 1 && !g_room_tv; // (HideRoomCode)
    p->room_revealed = g_sw[2] == 1 && g_room_tv;
    p->room_keep = g_room_keep;
    p->tv_settings = g_room[0] && (!g_phase[0] || !strcmp(g_phase, "lobby"));
    p->can_start = g_can_start && p->tv_settings;
    p->qr = g_qr;
    p->qr_size = g_qr_size;
}

// All of the canvas to the GamePad.
static void show_canvas(void) {
    for (size_t i = 0; i < (size_t)PW * PH * 4; i += 4) { // premultiplied for the GPU
        int a = g_canvas[i + 3];
        if (a == 255) continue;
        g_canvas[i] = (uint8_t)(g_canvas[i] * a / 255);
        g_canvas[i + 1] = (uint8_t)(g_canvas[i + 1] * a / 255);
        g_canvas[i + 2] = (uint8_t)(g_canvas[i + 2] * a / 255);
    }
    gfx_gx2_drc_overlay(g_canvas, PW, PH);
    g_overlay_shown = 1;
}

// The player's page: only what changed on it (the keys and the line being typed, what the pen added), or all of it.
static void redraw_player(void) {
    UiRect changed[UI_CHANGED];
    OSTime t0 = OSGetSystemTime();
    int shown = g_pressed >= 0 ? g_pressed : g_tapped >= 0 && ms_since(g_tapped_at) < 90 ? g_tapped : -1;
    int n = ui_draw_player(g_canvas, PW, PH, player_view(), shown, !g_overlay_shown || g_drawn_key != PLAYER_DRAWN, changed);
    if (!n) return;
    if (n < 0) show_canvas();
    for (int i = 0; i < n; i++)
        gfx_gx2_drc_overlay_part(g_canvas, PW, (uint32_t)changed[i].x, (uint32_t)changed[i].y, (uint32_t)changed[i].w, (uint32_t)changed[i].h);
    g_drawn_key = PLAYER_DRAWN;
    float ms = ms_between(t0, OSGetSystemTime()), *most = n < 0 ? &g_play_stats.page_ms : g_pen.on ? &g_play_stats.pen_ms : &g_play_stats.key_ms;
    if (ms > *most) *most = ms;
}

static void redraw(const UiPad* p) {
    // Shown at all only in Jackbox games (others keep the plain game on the GamePad).
    if (!g_jackbox || !g_canvas) {
        if (g_overlay_shown) gfx_gx2_drc_overlay(NULL, 0, 0);
        g_overlay_shown = 0;
        return;
    }
    if (g_play) {
        redraw_player();
        return;
    }
    uint32_t key = 2166136261u;
#define MIX(x) key = (key ^ (uint32_t)(x)) * 16777619u
    MIX(p->mirror);
    MIX(p->settings);
    MIX((uintptr_t)p->logo);
    MIX(p->pressed);
    MIX((uintptr_t)p->toast);
    MIX((uintptr_t)p->controller);
    for (const char* s = p->title; s && *s; s++) MIX(*s);
    for (int k = 0; k < UI_PAD_VOLS; k++) MIX(p->vol[k] + 7);
    for (int k = 0; k < UI_PAD_SWITCHES; k++) MIX(p->sw[k] + 3);
    for (const char* s = p->room; s && *s; s++) MIX(*s);
    MIX(p->room_hidden);
    MIX(p->room_revealed * 2 + p->room_keep);
    MIX(p->tv_settings);
    MIX(p->can_start);
    MIX(p->qr_size);
    for (int k = 0; k < UI_PAD_FONTS; k++) MIX((uintptr_t)g_font[k]);
#undef MIX
    if (key == PLAYER_DRAWN) key++;
    if (key == g_drawn_key && g_overlay_shown) return;
    g_drawn_key = key;
    ui_draw_gamepad(g_canvas, PW, PH, p);
    show_canvas();
}

// ---------------------------------------------------------------- the game's name

static void pretty_name(const char* folder_name, char* out, size_t n) {
    // (some games' folders have another name than the game)
    static const char* const KNOWN[][2] = {
        { "awshirt", "Tee K.O." }, { "blankyblank", "Blather 'Round" }, { "everyday", "The Devils and the Details" },
        { "jackboxtalks", "Talking Points" }, { "triviadeath2", "Trivia Murder Party 2" }, { "worldchampions", "Champ'd Up" },
    };
    for (size_t i = 0; i < sizeof(KNOWN) / sizeof(KNOWN[0]); i++)
        if (!strcmp(folder_name, KNOWN[i][0])) {
            snprintf(out, n, "%s", KNOWN[i][1]);
            return;
        }
    // "quiplash3" -> "Quiplash 3"
    size_t o = 0;
    for (size_t i = 0; folder_name[i] && o + 2 < n; i++) {
        char c = folder_name[i];
        if (c == '_' || c == '-') c = ' ';
        if (i > 0 && isdigit((unsigned char)c) && !isdigit((unsigned char)folder_name[i - 1]) && out[o - 1] != ' ') out[o++] = ' ';
        out[o++] = (char)(i == 0 ? toupper((unsigned char)c) : c);
    }
    out[o] = 0;
}

static char g_pack_title[64];

// ---------------------------------------------------------------- the GamePad as a player

static void play_over(void) {
    if (g_play_stats.taps)
        logf_pad(2, "GamePad: played with %u taps (%u shorter than a frame), %.1f readings a frame; pages drawn in up to %.0f ms, keys in up to %.0f ms",
                 (unsigned)g_play_stats.taps, (unsigned)g_play_stats.quick,
                 (double)g_play_stats.readings / (double)(g_play_stats.frames ? g_play_stats.frames : 1),
                 (double)g_play_stats.page_ms, (double)g_play_stats.key_ms);
    if (g_play_stats.lines)
        logf_pad(2, "GamePad: %u lines drawn, a frame's worth in up to %.0f ms", (unsigned)g_play_stats.lines, (double)g_play_stats.pen_ms);
    memset(&g_play_stats, 0, sizeof(g_play_stats));
    g_play = 0;
    g_play_turn = player_turn();
}

static void play_frame(void) {
    player_frame();
    if (player_view()->page == PLAYER_OFF) {
        play_over();
        return;
    }
    if (player_turn() != g_play_turn) { // the game wants something: the page comes up, with a short rumble
        g_play_turn = player_turn();
        show_player(1);
        static uint8_t on[15];
        memset(on, 0xff, sizeof(on));
        VPADControlMotor(VPAD_CHAN_0, on, 14);
    }
    const char* name = player_joined_as();
    if (name[0] && strcmp(name, g_play_name)) {
        snprintf(g_play_name, sizeof(g_play_name), "%s", name);
        FILE* f = fopen(NAME_FILE, "w");
        if (f) {
            fprintf(f, "%s\n", name);
            fclose(f);
        }
    }
}

static int key_at(int id) { // what the key types (or PLAYER_K_*); 0: it's no key
    return id >= PLAYER_KEY && id < PLAYER_KEY + PLAYER_KEYS ? player_key(player_view(), id - PLAYER_KEY).c : 0;
}

static uint32_t page_now(void) { // which of the player's pages shows; 0: another
    return g_play ? player_turn() * 16u + (uint32_t)player_view()->page : 0;
}

static const char* label_of(int id) {
    const PlayerView* v = player_view();
    int i = id - PLAYER_BUTTON;
    return i >= 0 && i < v->buttons ? v->button[i] : "";
}

// ---------------------------------------------------------------- the frame

void gamepad_start(const char* swf_path, const char* title) {
    gamepad_stop();
    g_on = 1;
    g_jackbox = 0;
    g_mirror = 1;
    g_chose_mirror = 0;
    g_polls = 0;
    g_polled = 0;
    for (int k = 0; k < UI_PAD_VOLS; k++) g_vol[k] = -1;
    for (int k = 0; k < UI_PAD_SWITCHES; k++) g_sw[k] = -1;
    snprintf(g_folder, sizeof(g_folder), SD "%s", swf_path);
    char* slash = strrchr(g_folder, '/');
    if (slash) *slash = 0;
    // (the Party Starter's loader is called TJSPLoader)
    snprintf(g_pack_title, sizeof(g_pack_title), "%s",
             title && !strcasecmp(title, "TJSPLoader") ? "The Jackbox Party Starter" : title ? title : "");
    {
        char low[300];
        size_t i = 0;
        for (; swf_path[i] && i + 1 < sizeof(low); i++) low[i] = (char)tolower((unsigned char)swf_path[i]);
        low[i] = 0;
        g_only_master = strstr(low, "drawful2") != NULL;
    }
    g_settings = 0;
    g_key_up = 0;
    g_actions_n = 0;
    g_lobby = 0;
    char unused[8];
    g_video_serial_base = rw_core_video_hint(unused, sizeof(unused));
    // The background outside a game's lobby: gamepad/menu_video.flv (if there is one).
    game_video("menu", g_menu_video, sizeof(g_menu_video));
    snprintf(g_title, sizeof(g_title), "%s", g_pack_title);
    g_hint_serial = 0xffffffffu; // (the menu's art is looked for once the game turns out to be a Jackbox one)
    g_game[0] = 0;
    g_canvas = (uint8_t*)malloc((size_t)PW * PH * 4);
    gfx_gx2_drc_own(0);
}

void gamepad_stop(void) {
    if (!g_on) return;
    g_on = 0;
    player_stop();
    play_over();
    g_tapped = -1;
    flv_close(&g_v);
    gfx_gx2_drc_own(0);
    gfx_gx2_drc_bg(0, 0);
    gfx_gx2_drc_overlay_free();
    g_overlay_shown = 0;
    free(g_canvas);
    g_canvas = NULL;
    free(g_logo);
    g_logo = NULL;
    for (int k = 0; k < UI_PAD_FONTS; k++) ui_set_pad_font_kind(k, NULL);
    free_fonts(g_font);
    g_video[0] = 0;
    g_video_from_config = 0;
    g_menu_video[0] = 0;
    free_image();
    g_image[0] = 0;
    g_img_path[0] = 0; // (a picture still being loaded is dropped when it's done)
    g_key_up = 0; // (the game is gone: nothing to let go of)
    g_actions_n = 0;
    g_room[0] = 0;
    g_room_polled = g_room_shown = 0;
    g_room_tv = g_room_keep = 0;
    g_phase[0] = 0;
    g_picker[0] = 0;
    g_picker_serial = 0xffffffffu;
    g_qr_size = 0;
    g_toast = NULL;
    g_touching = g_touch_ours = 0;
    g_pressed = g_press_start = -1;
    memset(&g_pen, 0, sizeof(g_pen));
}

int gamepad_jackbox(void) {
    return g_on && g_jackbox;
}

int gamepad_mirror(void) {
    return !g_on || g_mirror;
}

static void set_video(const char* path) {
    if (!strcmp(path, g_video)) return;
    snprintf(g_video, sizeof(g_video), "%s", path);
    flv_close(&g_v);
    if (g_video[0]) {
        logf_pad(2, "GamePad: background video %s", g_video);
        flv_open(&g_v, g_video);
    }
}

static void free_image(void) {
    if (g_image_tex) gfx_tex_free(g_image_tex);
    g_image_tex = g_image_serial = 0;
}

// The still background (the art thread loads it; image_frame takes it).
static void set_image(const char* path) {
    if (!strcmp(path, g_image)) return;
    snprintf(g_image, sizeof(g_image), "%s", path);
    free_image();
    if (g_img_state == 0) g_img_path[0] = 0; // (so a picture shown before, or one that failed, is loaded again)
}

static void image_frame(void) {
    if (g_img_state == 2) {
        // (a picture that's no longer wanted is dropped)
        if (g_img_px && !strcmp(g_img_path, g_image) && !g_image_tex) {
            g_image_tex = gfx_tex_create((uint32_t)g_img_w, (uint32_t)g_img_h, g_img_px, (uint32_t)g_img_w * 4);
            g_image_serial = g_image_tex ? gfx_tex_serial(g_image_tex) : 0;
        }
        free(g_img_px);
        g_img_px = NULL;
        __sync_synchronize();
        g_img_state = 0;
    }
    if (g_image[0] && !g_image_tex && g_img_state == 0 && strcmp(g_img_path, g_image) && start_art_thread()) {
        snprintf(g_img_path, sizeof(g_img_path), "%s", g_image);
        __sync_synchronize();
        g_img_state = 1;
    }
}

// The background for a game (or "menu"): its loop, else its picture, else the menu's loop, else the menu's picture.
static void use_background(const char* name) {
    char path[400];
    if (name && name[0] && game_video(name, path, sizeof(path))) {
        set_video(path);
        set_image("");
    } else if (name && name[0] && game_image(name, path, sizeof(path))) {
        set_video("");
        set_image(path);
    } else if (g_menu_video[0]) {
        set_video(g_menu_video);
        set_image("");
    } else {
        set_video("");
        set_image(game_image("menu", path, sizeof(path)) ? path : "");
    }
}

// The video the game itself played in its lobby (unless gamepad.txt names one): only one of this game's.
static void video_from_game(void) {
    if (g_video_from_config) return;
    char path[400];
    uint32_t serial = rw_core_video_hint(path, sizeof(path));
    if (serial == g_video_serial_base || !path[0]) return; // (none opened since this game started)
    if (!strcmp(path, g_video)) return;
    if (g_game[0]) {
        char part[80];
        snprintf(part, sizeof(part), "/games/%s/", g_game);
        if (!strstr(path, part)) return;
    }
    g_lobby = 1;
    set_video(path);
    set_image(""); // (the lobby's video from here on)
}

static void room_frame(void) {
    // A code shown with a tap hides again after 8 s (unless kept), on the TV too.
    if (g_room_tv && !g_room_keep && ms_since(g_room_shown) > 8000) {
        if (in_lobby()) tap_key(' '); // (Space only means that there)
        g_room_tv = 0;
    }
    if (g_room_polled && ms_since(g_room_polled) < 1000) return;
    g_room_polled = OSGetSystemTime();
    if (rw_core_room_phase(g_phase, sizeof(g_phase)) < 0) g_phase[0] = 0;
    char code[16];
    if (rw_core_room_code(code, sizeof(code)) < 0) code[0] = 0;
    if (!strcmp(code, g_room)) return;
    snprintf(g_room, sizeof(g_room), "%s", code);
    player_room(g_room);
    g_qr_size = 0;
    g_room_tv = g_room_keep = 0; // (a new room starts with its code as the game shows it)
    if (!code[0]) return;
    logf_pad(2, "GamePad: room %s", code);
    // (Just the page: jackbox.tv doesn't fill in a code from the link, so players type the one shown here.)
    const char* url = "https://jackbox.tv";
    static uint8_t qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
    if (qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN, 10, qrcodegen_Mask_AUTO, true)) {
        g_qr_size = qrcodegen_getSize(qr);
        for (int y = 0; y < g_qr_size; y++)
            for (int x = 0; x < g_qr_size; x++) g_qr[y * g_qr_size + x] = qrcodegen_getModule(qr, x, y) ? 1 : 0;
    }
}

// The game the pack's picker shows changed (it plays that game's tutorial video on the TV): its background loop
// on the GamePad, gamepad/<game>_video.flv, else the menu's.
static void picker_frame(void) {
    char name[64];
    uint32_t serial = rw_core_picker_hint(name, sizeof(name));
    if (serial == g_picker_serial) return;
    g_picker_serial = serial;
    snprintf(g_picker, sizeof(g_picker), "%s", name);
    if (g_game[0] || g_lobby || g_video_from_config) return; // (in a game: its own)
    use_background(g_picker);
}

static void art_frame(void) {
    if (!g_jackbox) return;
    // The game of the pack being played changed: look for its art.
    char game[64];
    uint32_t serial = rw_core_game_hint(game, sizeof(game));
    if (!strcmp(game, "picker")) game[0] = 0; // (a pack's picker is the pack's menu, with the menu's art)
    if (serial != g_hint_serial && g_job_state == 0) {
        g_hint_serial = serial;
        snprintf(g_game, sizeof(g_game), "%s", game);
        if (game[0]) pretty_name(game, g_title, sizeof(g_title));
        else snprintf(g_title, sizeof(g_title), "%s", g_pack_title);
        if (!player_plays(g_game)) player_stop(); // (the game it was in is over)
        // A new game (or back to the pack's menu): its own loop (gamepad/<game>_video.flv), else the menu's, until
        // it opens its lobby video.
        char unused[8];
        g_video_serial_base = rw_core_video_hint(unused, sizeof(unused));
        g_lobby = 0;
        g_video_from_config = 0;
        use_background(g_game[0] ? g_game : g_picker);
        ask_art();
    }
    if (g_job_state == 2) {
        if (g_job_for == g_hint_serial && g_on) {
            free(g_logo);
            g_logo = g_job.logo;
            g_logo_w = g_job.logo_w;
            g_logo_h = g_job.logo_h;
            for (int k = 0; k < UI_PAD_FONTS; k++) ui_set_pad_font_kind(k, NULL);
            free_fonts(g_font);
            for (int k = 0; k < UI_PAD_FONTS; k++) g_font[k] = g_job.font[k];
            set_fonts();
            if (g_job.title[0]) snprintf(g_title, sizeof(g_title), "%s", g_job.title);
            g_video_from_config = g_job.video[0] != 0;
            if (g_video_from_config) {
                char full[720];
                snprintf(full, sizeof(full), "%s/%s", g_folder, g_job.video);
                set_video(full);
            }
        } else {
            free(g_job.logo);
            free_fonts(g_job.font);
        }
        g_job.logo = NULL;
        for (int k = 0; k < UI_PAD_FONTS; k++) g_job.font[k] = NULL;
        __sync_synchronize();
        g_job_state = 0;
    }
}

// ---------------------------------------------------------------- touches

int gamepad_every_touch(void) {
    return g_on && g_play;
}

static void pen_to(float x, float y) {
    float ux, uy;
    if (ui_player_pen(player_view(), PW, PH, x, y, &ux, &uy)) player_pen(1, ux, uy);
}

// A reading of the finger that draws. It's a reading behind: the last one before a finger or the stylus is lifted can be
// off to a side, so it only counts if it goes on like the ones before.
static void pen(const VPADStatus* s, int down) {
    float x = 0, y = 0, step = 0;
    if (down) {
        VPADTouchData tp;
        if (!s->tpNormal.touched) return;
        VPADGetTPCalibratedPointEx(VPAD_CHAN_0, VPAD_TP_1920X1080, &tp, &s->tpNormal); // (as fine as it goes)
        if (tp.validity != VPAD_VALID) return;
        x = (float)tp.x * PW / 1920.0f;
        y = (float)tp.y * PH / 1080.0f;
        if (g_pen.n && x == g_pen.x && y == g_pen.y) return; // (it hasn't moved, or it's the same reading again)
        if (g_pen.n) {
            step = sqrtf((x - g_pen.x) * (x - g_pen.x) + (y - g_pen.y) * (y - g_pen.y));
            pen_to(g_pen.x, g_pen.y);
        }
        g_pen.x = x;
        g_pen.y = y;
        g_pen.slip = g_pen.n > 1 && step > 2 * g_pen.step + 6;
        g_pen.step = step;
        g_pen.n++;
        return;
    }
    if (g_pen.n && !g_pen.slip) pen_to(g_pen.x, g_pen.y);
    if (g_pen.n) g_play_stats.lines++;
    player_pen(0, 0, 0);
    memset(&g_pen, 0, sizeof(g_pen));
}

// One reading of the touch screen (down: there's a finger on it). Returns 1 when the touch is the GamePad screen's.
static int touch(const VPADStatus* s, int down) {
    if (!down) {
        if (!g_touching) return 0;
        int id = g_pressed, ours = g_touch_ours;
        g_touching = g_touch_ours = 0;
        g_pressed = g_press_start = -1;
        if (g_pen.on) {
            pen(s, 0);
            return ours;
        }
        if (ours && id >= 0 && !g_repeating) {
            if (g_play) {
                g_play_stats.taps++;
                if (key_at(id)) {
                    g_tapped = id;
                    g_tapped_at = OSGetSystemTime();
                }
            }
            press(id);
        }
        return ours;
    }
    if (g_pen.on) {
        pen(s, 1);
        return 1;
    }
    VPADTouchData tp;
    VPADGetTPCalibratedPointEx(VPAD_CHAN_0, VPAD_TP_854X480, &tp, &s->tpNormal);
    if (tp.validity != VPAD_VALID) // (a finger that's only just there, or about to go)
        return g_touching ? g_touch_ours : g_jackbox && !g_mirror;
    int hit = -1;
    if (g_jackbox && g_play) {
        hit = ui_player_hit(player_view(), PW, PH, tp.x, tp.y);
    } else if (g_jackbox) {
        UiPad view;
        fill_view(&view);
        hit = ui_gamepad_hit(&view, PW, PH, tp.x, tp.y);
    }
    if (!g_touching) {
        g_touching = 1;
        g_touch_ours = g_jackbox && (!g_mirror || hit == UI_PAD_MENU);
        g_press_start = g_touch_ours ? hit : -1;
        g_press_x = tp.x;
        g_press_y = tp.y;
        g_press_at = OSGetSystemTime();
        g_press_page = page_now();
        snprintf(g_press_label, sizeof(g_press_label), "%s", label_of(hit));
        g_repeating = 0;
        g_tapped = -1;
        if (g_press_start == PLAYER_CANVAS) {
            g_pressed = PLAYER_CANVAS;
            g_pen.on = 1;
            pen(s, 1);
            return 1;
        }
    }
    if (!g_touch_ours) return 0;
    if (g_press_start < 0) return 1; // (it began beside everything, or the page has changed since)
    // A finger wavers a little, most of all while it's lifted. Between letters it may slide; anything else is let go of.
    int near = abs(tp.x - g_press_x) <= 12 && abs(tp.y - g_press_y) <= 12;
    if (near && (g_pressed == g_press_start || g_pressed < 0)) g_pressed = g_press_start;
    else if (key_at(g_press_start) >= ' ') g_pressed = key_at(hit) >= ' ' ? hit : -1;
    else g_pressed = hit == g_press_start ? hit : -1;
    return 1;
}

int gamepad_frame(const VPADStatus* vs, int n, float logic_ms) {
    if (!g_on) return 0;
    // The settings: every 2 s (and at once after a press), so a change made in the game's own menu shows here too.
    if (!g_polled || ms_since(g_polled) >= 2000) poll_settings();
    art_frame();
    if (g_jackbox) {
        picker_frame();
        video_from_game();
        image_frame();
        room_frame();
        play_frame();
        video_step(logic_ms);
        choose_background();
    }
    if (g_toast && ms_since(g_toast_at) > 2500) g_toast = NULL;
    actions_frame();

    // The page changed under the finger: it doesn't press what's there now.
    if (g_touching && (g_press_page != page_now() || strcmp(g_press_label, label_of(g_press_start)))) {
        g_press_start = g_pressed = -1;
        memset(&g_pen, 0, sizeof(g_pen));
    }
    int took = g_touch_ours;
    if (vs && n > 0) {
        int was = g_touching;
        uint32_t taps = g_play_stats.taps;
        took = 0;
        for (int i = n - 1; i >= 0; i--) { // (the oldest first)
            int down = vs[i].tpNormal.touched;
            // (one reading without the finger in the middle of a touch: it was there all the same)
            if (!down && i > 0 && i < n - 1) down = vs[i + 1].tpNormal.touched && vs[i - 1].tpNormal.touched;
            took |= touch(&vs[i], down);
        }
        if (g_play) {
            g_play_stats.frames++;
            g_play_stats.readings += (uint32_t)n;
            if (g_play_stats.taps - taps > (uint32_t)(was != 0)) g_play_stats.quick += g_play_stats.taps - taps - (uint32_t)(was != 0);
        }
    } else if (g_touching && !g_touch_ours) {
        g_touching = 0;
    }
    // Delete, held down.
    if (g_play && key_at(g_pressed) == PLAYER_K_BACK && ms_since(g_press_at) > 500 && (!g_repeating || ms_since(g_repeat_at) >= 80)) {
        g_repeating = 1;
        g_repeat_at = OSGetSystemTime();
        press(g_pressed);
    }
    UiPad view;
    fill_view(&view);
    redraw(&view);
    return took;
}
