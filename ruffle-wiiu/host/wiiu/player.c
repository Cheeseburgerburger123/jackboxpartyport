// The GamePad as a player in the game's own room (player.h).
//
// How a phone plays, as jackbox.tv does it: it looks the room up (GET /api/v2/rooms/<code>, which names the server the
// room is on), opens a WebSocket to /api/v2/rooms/<code>/play there and is welcomed with a number, N. From then on the
// server passes on every change the game makes to the objects this phone may see, as {"opcode":"object","result":
// {"key":...,"val":...}}, and the phone answers by changing objects the game set out for it.
//
// Quiplash 3 comes in two forms:
//  - the Party Starter's: player:N says what to show ("kind": lobby, writing, voting, waiting, postGame) and names the
//    objects to answer in ("textKey" for the words as they're typed, "responseKey" for {"action":"submit"} and such);
//  - Party Pack 7's, older: the room's object with the player's own over it ("state": Lobby, EnterSingleText,
//    EnterTextList, MakeSingleChoice), answered with messages to the game (client/send) or, for words, in "textKey".
//
// Tee K.O. is like the first ("kind": lobby, drawing, writing, assembling, voting, waiting, postGame), with drawings
// (doodle.h). Each is an object of its own on the server, which the player's object only names ({"$ref":"<key>"}); lines
// are added to it with doodle/stroke, taken away with doodle/undo, and locking it hands it in.
#include "player.h"
#include "doodle.h"
#include "../rw_core.h"
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Where rooms are looked up. (A test build names its own stand-in.)
#ifndef PLAYER_HOST
#define PLAYER_HOST "ecast.jackboxgames.com"
#define PLAYER_PORT 443
#define PLAYER_TLS 1
#endif

#define CONNECT_MS 20000   // for one step of joining
#define RETRY_FOR_MS 90000 // a lost connection is tried again for this long
#define QUIET_MS 20000     // nothing heard for this long: asks the server for a sign of life (45 s quiet = closed)
#define DRAFT_MS 400       // words being typed are passed on this often, so what's there counts when time runs out
#define LOOK_MS 1500       // a drawing the game speaks of and hasn't sent is asked for after this long

static void logf_pl(int level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void logf_pl(int level, const char* fmt, ...) {
    char m[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof(m), fmt, ap);
    va_end(ap);
    plat_log(level, m);
}

static uint64_t now_ms(void) {
    return plat_time_ns() / 1000000u;
}

// ---------------------------------------------------------------- state

enum { STEP_OFF, STEP_LOOKUP, STEP_UPGRADE, STEP_WELCOME, STEP_IN, STEP_RETRY };

static struct {
    int step;
    uint32_t sock;
    uint32_t conn;      // counts the connections: a new one often gets the number of the one just closed
    uint64_t since;     // when the step began
    int asked;          // its request was sent
    uint64_t heard, pinged;
    char room[16];      // the room being joined
    char host[128];     // the server it's on
    char name[40];
    char user[40];      // this console's id for as long as it runs: a player who comes back is known by it
    int id;             // the player's number in member_of, and the word that proves it
    char secret[80];
    char member_of[16];
    uint32_t seq;
    int tries;
    uint64_t retry_at, lost_at;
} P;

static PlayerView V;
static uint32_t g_turn;
static char g_room_now[16];  // the game's room (gamepad.c sees it change)
static int g_old;            // the older form
static char g_mine[65536], g_room_obj[24576]; // what the game shows this player, and everyone (JSON)
static uint32_t g_prompt_id, g_vote_id, g_shirt_id; // which prompt, vote and T-shirt are on the page
static char g_text_key[40], g_response_key[40];
static char g_choice_action[PLAYER_CHOICES][24], g_choice_key[PLAYER_CHOICES][40]; // (JSON values)
static int g_vote_many;      // the older form's "multiple" vote
static int g_draft;          // words typed since they were last passed on
static uint64_t g_draft_at;
static uint32_t g_hand_in;   // the words were sent to be handed in: the submit follows once the server took them
static int g_slogans;        // the words are slogans: after each one comes another
static int g_next_slogan;    // the line was cleared for the next one (before the game asked for it)
static char g_quote[PLAYER_TEXT]; // the victory quote given last

// Drawing.
const uint32_t player_pens[PLAYER_PENS] = { 0x000000, 0xf32938, 0xffa500, 0xf8e655, 0x44d582, 0x0046ae, 0xbc4df8, 0x634a2c, 0xffffff };
const uint32_t player_papers[PLAYER_PAPERS] = { 0x2f5f9d, 0xd02c41, 0x2a3a2a, 0x0d162d, 0x51346c, 0x43342e, 0x080808, 0x505253 };
const float player_widths[PLAYER_WIDTHS] = { 5, 12, 18 };
#define PEN_POINTS 1000      // (a longer line goes on as another)
#define PEN_STEP 0.5f        // the least the pen moves, in units
#define PEN_OFF 0.4f         // points that change a line by less than this are left out
static uint32_t g_pen[PEN_POINTS]; // the line being drawn
static float g_pen_x, g_pen_y;     // where the pen is
static char g_canvas[DOODLE_KEY];  // the drawing on the page
static uint32_t g_line_seq;        // the last line or undo sent
static int g_lines_sent;
static struct { char key[DOODLE_KEY]; uint64_t at; int tries; } g_look; // a drawing to ask the server for, and when (0: none)

enum { ACT_NONE, ACT_START, ACT_CANCEL, ACT_SAME, ACT_NEW, ACT_JOIN, ACT_CLOSE };
static int g_act[3];

enum { SENT_OTHER, SENT_TEXT, SENT_SUBMIT, SENT_VOTE, SENT_LINE, SENT_LOCK, SENT_LOOK };
static struct { uint32_t seq; int what; } g_asked[32]; // what was sent and not answered yet
static int g_asked_n;

// ---------------------------------------------------------------- JSON, read where it lies

static const char* js_ws(const char* p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

// Just past the string that starts at p (at its quote), or NULL.
static const char* js_string_end(const char* p) {
    for (p++; *p && *p != '"'; p++)
        if (*p == '\\' && !*++p) return NULL;
    return *p ? p + 1 : NULL;
}

// Just past the value at p, or NULL if it's cut off.
static const char* js_end(const char* p) {
    p = js_ws(p);
    if (*p == '"') return js_string_end(p);
    if (*p != '{' && *p != '[') {
        const char* from = p;
        while (*p && !strchr(",]} \t\r\n", *p)) p++;
        return p > from ? p : NULL;
    }
    int depth = 0;
    while (*p) {
        if (*p == '"') {
            if (!(p = js_string_end(p))) return NULL;
            continue;
        }
        if (*p == '{' || *p == '[') depth++;
        if ((*p == '}' || *p == ']') && --depth == 0) return p + 1;
        p++;
    }
    return NULL;
}

// Steps through an object or an array.
typedef struct { const char* p; char close; } JsList;

static JsList js_list(const char* v) {
    JsList l = { NULL, 0 };
    if (!v) return l;
    v = js_ws(v);
    if (*v == '{' || *v == '[') {
        l.p = v + 1;
        l.close = *v == '{' ? '}' : ']';
    }
    return l;
}

// The next value (an object's key, at its quote, goes to *key), or NULL at the end.
static const char* js_next(JsList* l, const char** key) {
    if (!l->p) return NULL;
    const char* p = js_ws(l->p);
    if (*p == ',') p = js_ws(p + 1);
    l->p = NULL;
    if (!*p || *p == l->close) return NULL;
    if (l->close == '}') {
        if (*p != '"') return NULL;
        if (key) *key = p;
        if (!(p = js_string_end(p))) return NULL;
        p = js_ws(p);
        if (*p != ':') return NULL;
        p = js_ws(p + 1);
    }
    l->p = js_end(p);
    return l->p ? p : NULL;
}

static const char* js_get(const char* obj, const char* name) {
    size_t n = strlen(name);
    JsList l = js_list(obj);
    const char *key = NULL, *v;
    if (l.close != '}') return NULL;
    while ((v = js_next(&l, &key)))
        if (!strncmp(key + 1, name, n) && key[n + 1] == '"') return v;
    return NULL;
}

static int js_null(const char* v) {
    return !v || !strncmp(v, "null", 4);
}

static int js_true(const char* v) {
    return v && !strncmp(v, "true", 4);
}

static int whole(const char* s) {
    long n = strtol(s, NULL, 10);
    return n > 2000000000 ? 2000000000 : n < -2000000000 ? -2000000000 : (int)n;
}

static int js_int(const char* v, int none) {
    return v && (*v == '-' || isdigit((unsigned char)*v)) ? whole(v) : none;
}

// A number (strtof reads them too, but takes long over the thousands in a drawing).
static float js_float(const char* v) {
    if (!v) return 0;
    int minus = *v == '-';
    float n = 0, part = 1;
    for (v += minus; isdigit((unsigned char)*v); v++) n = n * 10 + (float)(*v - '0');
    if (*v == '.')
        for (v++; isdigit((unsigned char)*v); v++) n += (part *= 0.1f) * (float)(*v - '0');
    if (*v == 'e' || *v == 'E') n *= powf(10, (float)whole(v + 1));
    return minus ? -n : n;
}

// The i-th value of a list (NULL: there are fewer); how many there are goes to *n.
static const char* js_item(const char* list, int i, int* n) {
    JsList l = js_list(list);
    const char *v, *found = NULL;
    for (*n = 0; (v = js_next(&l, NULL)); ++*n)
        if (*n == i) found = v;
    return found;
}

static int hex4(const char* p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        int c = (unsigned char)p[i];
        if (!isxdigit(c)) return -1;
        v = v * 16 + (isdigit(c) ? c - '0' : tolower(c) - 'a' + 10);
    }
    return v;
}

// Appends a letter as UTF-8, if all of it fits.
static size_t put_letter(char* out, size_t at, size_t cap, uint32_t c) {
    char b[4];
    size_t n = 0;
    if (c < 0x80) b[n++] = (char)c;
    else if (c < 0x800) {
        b[n++] = (char)(0xc0 | c >> 6);
        b[n++] = (char)(0x80 | (c & 63));
    } else if (c < 0x10000) {
        b[n++] = (char)(0xe0 | c >> 12);
        b[n++] = (char)(0x80 | (c >> 6 & 63));
        b[n++] = (char)(0x80 | (c & 63));
    } else {
        b[n++] = (char)(0xf0 | (c >> 18 & 7));
        b[n++] = (char)(0x80 | (c >> 12 & 63));
        b[n++] = (char)(0x80 | (c >> 6 & 63));
        b[n++] = (char)(0x80 | (c & 63));
    }
    if (at + n >= cap) return at;
    memcpy(out + at, b, n);
    out[at + n] = 0;
    return at + n;
}

// A string's text (a number or a true as it's written; "" for null or nothing). Returns its length.
static size_t js_str(const char* v, char* out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    if (js_null(v)) return 0;
    if (*v != '"') {
        const char* e = *v == '{' || *v == '[' ? NULL : js_end(v);
        if (!e || (size_t)(e - v) >= cap) return 0;
        memcpy(out, v, (size_t)(e - v));
        out[e - v] = 0;
        return (size_t)(e - v);
    }
    for (v++; *v && *v != '"';) {
        unsigned char c = (unsigned char)*v++;
        if (c == '\\') {
            c = (unsigned char)*v++;
            if (!c) break;
            if (c == 'u') {
                int u = hex4(v);
                if (u < 0) break;
                v += 4;
                if (u >= 0xd800 && u < 0xdc00 && v[0] == '\\' && v[1] == 'u') {
                    int lo = hex4(v + 2);
                    if (lo >= 0xdc00 && lo < 0xe000) {
                        u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
                        v += 6;
                    }
                }
                n = put_letter(out, n, cap, (uint32_t)u);
                continue;
            }
            n = put_letter(out, n, cap, c == 'n' ? '\n' : c == 't' ? ' ' : c == 'r' || c == 'b' || c == 'f' ? ' ' : c);
        } else if (c < 0x80) {
            n = put_letter(out, n, cap, c);
        } else { // (a letter of several bytes, whole or not at all)
            size_t more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1, i = 0;
            while (i < more && ((unsigned char)v[i] & 0xc0) == 0x80) i++;
            if (i == more && n + more + 1 < cap) {
                out[n++] = (char)c;
                memcpy(out + n, v, more);
                n += more;
                out[n] = 0;
            }
            v += i;
        }
    }
    return n;
}

// The value itself, as JSON ("" if it's too long to keep).
static void js_copy(const char* v, char* out, size_t cap) {
    const char* e = v ? js_end(v) : NULL;
    out[0] = 0;
    if (!e) return;
    if ((size_t)(e - v) >= cap) {
        logf_pl(1, "player: an object of %u bytes is too big to keep", (unsigned)(e - v));
        return;
    }
    memcpy(out, v, (size_t)(e - v));
    out[e - v] = 0;
}

// ---------------------------------------------------------------- the game's text

static uint32_t entity(const char* p, size_t* used) {
    static const struct { const char* name; uint32_t c; } NAMES[] = {
        { "quot;", '"' }, { "apos;", '\'' }, { "amp;", '&' }, { "lt;", '<' }, { "gt;", '>' }, { "nbsp;", ' ' },
        { "rsquo;", 0x2019 }, { "lsquo;", 0x2018 }, { "rdquo;", 0x201d }, { "ldquo;", 0x201c }, { "hellip;", 0x2026 },
        { "mdash;", 0x2014 }, { "ndash;", 0x2013 },
    };
    *used = 0;
    if (p[1] == '#') {
        int hex = p[2] == 'x' || p[2] == 'X';
        char* end;
        unsigned long c = strtoul(p + (hex ? 3 : 2), &end, hex ? 16 : 10);
        if (*end != ';' || !c || c > 0x10ffff) return 0;
        *used = (size_t)(end + 1 - p);
        return (uint32_t)c;
    }
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        size_t n = strlen(NAMES[i].name);
        if (!strncmp(p + 1, NAMES[i].name, n)) {
            *used = n + 1;
            return NAMES[i].c;
        }
    }
    return 0;
}

// The game's markup as plain text: [i] and the like (and HTML's tags) go, &quot; and the like become what they mean.
// With `kinds`, each line starts with what it is (PLAYER_LINE, _HEADER, _ANSWER), from [line], [header], [answer].
static void plain(const char* in, char* out, size_t cap, int html, int kinds) {
    static const char* const TAGS[] = { "[i]", "[/i]", "[b]", "[/b]", "[u]", "[/u]" };
    static const struct { const char* tag; char kind; } BLOCKS[] = {
        { "[line]", PLAYER_LINE }, { "[/line]", 0 }, { "[header]", PLAYER_HEADER }, { "[/header]", 0 },
        { "[answer]", PLAYER_ANSWER }, { "[/answer]", 0 },
    };
    size_t n = 0;
    char kind = PLAYER_LINE;
    int fresh = 1; // nothing on this line yet
    out[0] = 0;
    while (*in) {
        int newline = 0;
        uint32_t c = 0;
        size_t used = 0;
        if (*in == '[') {
            for (size_t i = 0; i < sizeof(TAGS) / sizeof(TAGS[0]) && !used; i++)
                if (!strncmp(in, TAGS[i], strlen(TAGS[i]))) used = strlen(TAGS[i]);
            for (size_t i = 0; i < sizeof(BLOCKS) / sizeof(BLOCKS[0]) && !used; i++)
                if (!strncmp(in, BLOCKS[i].tag, strlen(BLOCKS[i].tag))) {
                    used = strlen(BLOCKS[i].tag);
                    kind = BLOCKS[i].kind ? BLOCKS[i].kind : PLAYER_LINE;
                    newline = 1;
                }
        } else if (html && *in == '<' && (isalpha((unsigned char)in[1]) || in[1] == '/')) {
            const char* end = strchr(in, '>');
            if (end) {
                used = (size_t)(end + 1 - in);
                const char* t = in + (in[1] == '/' ? 2 : 1);
                newline = !strncmp(t, "br", 2) || !strncmp(t, "div", 3) || !strncmp(t, "p", 1) || !strncmp(t, "li", 2) ||
                          (t[0] == 'h' && isdigit((unsigned char)t[1]));
            }
        } else if (*in == '&') {
            c = entity(in, &used);
        } else if (*in == '\n') {
            used = 1;
            newline = 1;
        }
        if (newline) {
            if (!fresh && n + 1 < cap) {
                while (n && out[n - 1] == ' ') n--;
                out[n++] = '\n';
                out[n] = 0;
            }
            fresh = 1;
            in += used;
            continue;
        }
        if (used && !c) { // (a tag that only changes the look)
            in += used;
            continue;
        }
        if (fresh && *in == ' ' && !c) { // (no line starts with a space)
            in++;
            continue;
        }
        if (fresh && kinds && n + 2 < cap) out[n++] = kind, out[n] = 0;
        fresh = 0;
        if (c) {
            n = put_letter(out, n, cap, c);
            in += used;
            continue;
        }
        unsigned char b = (unsigned char)*in;
        size_t len = b < 0xc0 ? 1 : b >= 0xf0 ? 4 : b >= 0xe0 ? 3 : 2, have = 1;
        while (have < len && ((unsigned char)in[have] & 0xc0) == 0x80) have++;
        if (have == len && n + len < cap) {
            memcpy(out + n, in, len);
            n += len;
            out[n] = 0;
        }
        in += have;
    }
    while (n && (out[n - 1] == '\n' || out[n - 1] == ' ')) out[--n] = 0;
}

// A text of the game's: a string, or (the older form) {"html":...} or {"text":...}.
static void game_text(const char* v, char* out, size_t cap, int kinds) {
    static char raw[4096];
    int html = 0;
    out[0] = 0;
    if (js_null(v)) return;
    if (*v == '{') {
        const char* h = js_get(v, "html");
        html = !js_null(h);
        v = html ? h : js_get(v, "text");
    }
    js_str(v, raw, sizeof(raw));
    plain(raw, out, cap, html, kinds);
}

// "#rrggbb" (or "#rgb"); "transparent" is an eraser.
static uint32_t js_color(const char* v, int* eraser) {
    char s[24];
    js_str(v, s, sizeof(s));
    if (eraser) *eraser = !strcmp(s, "transparent");
    size_t n = strspn(s + (s[0] == '#'), "0123456789abcdefABCDEF");
    if (s[0] != '#' || n < 3) return 0;
    uint32_t c = (uint32_t)strtoul(s + 1, NULL, 16);
    if (n < 6) {
        if (n == 4) c >>= 4;
        else if (n == 5) return 0;
        return (c >> 8 & 15) * 0x110000 + (c >> 4 & 15) * 0x1100 + (c & 15) * 0x11;
    }
    return n == 8 ? c >> 8 : c & 0xffffff;
}

static int letters(const char* s) {
    int n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xc0) != 0x80;
    return n;
}

static uint32_t mix(uint32_t h, const char* s) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return (h ^ 255u) * 16777619u;
}

// (the same for a value as it's written)
static uint32_t mix_value(uint32_t h, const char* v) {
    const char* e = v ? js_end(v) : NULL;
    for (; e && v < e; v++) h = (h ^ (unsigned char)*v) * 16777619u;
    return (h ^ 255u) * 16777619u;
}

// ---------------------------------------------------------------- sending

typedef struct { char* s; size_t cap, n; int cut; } Out; // (cut: it didn't all fit)
#define OUT(o, size) static char o##_s[size]; o##_s[0] = 0; Out o = { o##_s, sizeof(o##_s), 0, 0 }
#define OUT_MOST 28672 // (a line of PEN_POINTS points)

static void put(Out* o, const char* s) {
    size_t n = strlen(s);
    if (o->n + n >= o->cap) {
        o->cut = 1;
        return;
    }
    memcpy(o->s + o->n, s, n + 1);
    o->n += n;
}

static void putf(Out* o, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void putf(Out* o, const char* fmt, ...) {
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    put(o, b);
}

static void put_json(Out* o, const char* s) {
    put(o, "\"");
    for (; *s; s++) {
        char b[8] = { *s, 0 };
        if (*s == '"' || *s == '\\') snprintf(b, sizeof(b), "\\%c", *s);
        else if (*s == '\n') snprintf(b, sizeof(b), "\\n");
        else if ((unsigned char)*s < 32) snprintf(b, sizeof(b), "\\u%04x", (unsigned char)*s);
        put(o, b);
    }
    put(o, "\"");
}

static void put_url(Out* o, const char* s) {
    for (; *s; s++) {
        if (isalnum((unsigned char)*s) || strchr("-_.~", *s)) putf(o, "%c", *s);
        else putf(o, "%%%02X", (unsigned char)*s);
    }
}

// A WebSocket frame (a client's are scrambled with a mask of their own).
static int send_frame(int op, const char* data, size_t n) {
    static uint8_t f[OUT_MOST + 128];
    if (n + 16 > sizeof(f)) return 0;
    size_t h = 2;
    f[0] = (uint8_t)(0x80 | op);
    if (n < 126) f[1] = (uint8_t)(0x80 | n);
    else {
        f[1] = 0x80 | 126;
        f[2] = (uint8_t)(n >> 8);
        f[3] = (uint8_t)n;
        h = 4;
    }
    uint8_t* mask = f + h;
    plat_random(mask, 4);
    h += 4;
    for (size_t i = 0; i < n; i++) f[h + i] = (uint8_t)data[i] ^ mask[i & 3];
    return plat_sock_send(P.sock, f, (uint32_t)(h + n)) == h + n;
}

// Sends a request; its number (0 if it couldn't be sent). `what`: how its answer is taken (SENT_*).
static uint32_t say(const char* opcode, const Out* params, int what) {
    if (P.step != STEP_IN) return 0;
    OUT(o, OUT_MOST + 100);
    uint32_t seq = P.seq + 1;
    putf(&o, "{\"seq\":%u,\"opcode\":\"%s\",\"params\":", (unsigned)seq, opcode);
    put(&o, params->s);
    put(&o, "}");
    if (o.cut || params->cut || !send_frame(1, o.s, o.n)) {
        logf_pl(1, "player: couldn't send %s", opcode);
        return 0;
    }
    P.seq = seq;
    if (what != SENT_LINE || g_lines_sent < 5) logf_pl(2, "player: out %.250s", o.s); // (a drawing has many)
    if (g_asked_n == (int)(sizeof(g_asked) / sizeof(g_asked[0]))) memmove(g_asked, g_asked + 1, sizeof(g_asked[0]) * (size_t)--g_asked_n);
    g_asked[g_asked_n].seq = seq;
    g_asked[g_asked_n++].what = what;
    return seq;
}

// Changes one of the objects the game set out for this player.
static uint32_t say_object(const char* key, const char* val, int what) {
    OUT(o, 2600);
    put(&o, "{\"key\":");
    put_json(&o, key);
    put(&o, ",\"val\":");
    put(&o, val);
    put(&o, "}");
    return key[0] ? say("object/update", &o, what) : 0;
}

// A message to the game itself (the older form).
static uint32_t say_game(const char* body, int what) {
    OUT(o, 2600);
    putf(&o, "{\"from\":%d,\"to\":1,\"body\":", P.id);
    put(&o, body);
    put(&o, "}");
    return say("client/send", &o, what);
}

static uint32_t say_action(const char* action, int what) {
    char b[80];
    snprintf(b, sizeof(b), "{\"action\":\"%s\"}", action);
    return g_old ? say_game(b, what) : say_object(g_response_key, b, what);
}

// The answer's lines, one after another (blank ones left out).
static void answer(char* out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < V.fields; i++) {
        const char* s = V.text[i];
        while (*s == ' ') s++;
        if (!*s) continue;
        n += (size_t)snprintf(out + n, cap - n, "%s%s", n ? "\n" : "", s);
        if (n >= cap) return;
    }
}

static uint32_t say_words(const char* words) {
    OUT(o, 2600);
    if (g_text_key[0]) {
        put(&o, "{\"key\":");
        put_json(&o, g_text_key);
        put(&o, ",\"val\":");
        put_json(&o, words);
        put(&o, "}");
        g_draft = 0;
        g_draft_at = now_ms();
        return say("text/update", &o, SENT_TEXT);
    }
    if (!g_old) return 0;
    put(&o, "{\"action\":\"write\",");
    if (V.fields > 1) {
        put(&o, "\"entries\":[");
        for (int i = 0; i < V.fields; i++) {
            if (i) put(&o, ",");
            put_json(&o, V.text[i]);
        }
        put(&o, "]}");
    } else {
        put(&o, "\"entry\":");
        put_json(&o, words[0] ? words : " ");
        put(&o, "}");
    }
    char body[1200];
    snprintf(body, sizeof(body), "%s", o.s);
    return say_game(body, SENT_TEXT);
}

// {"key":<key>}, for what is about a whole object.
static uint32_t say_key(const char* opcode, const char* key, int what) {
    OUT(o, 1000);
    put(&o, "{\"key\":");
    put_json(&o, key);
    put(&o, "}");
    return key[0] ? say(opcode, &o, what) : 0;
}

// A drawing's number, kept in steps, as a phone writes it: 12.5
static void put_steps(Out* o, uint32_t v, float steps) {
    unsigned c = steps == 100.0f ? v : (unsigned)((float)v * 100.0f / steps + 0.5f);
    char b[16];
    snprintf(b, sizeof(b), c % 10 ? "%u.%02u" : c % 100 ? "%u.%u" : "%u", c / 100, c % 10 ? c % 100 : c / 10 % 10);
    put(o, b);
}

static uint32_t say_line(const Doodle* d, uint32_t rgb, float weight, const uint32_t* p, int n) {
    OUT(o, OUT_MOST);
    put(&o, "{\"key\":");
    put_json(&o, d->key);
    putf(&o, ",\"color\":\"#%06x\",\"weight\":%g,\"layer\":0,\"points\":[", (unsigned)rgb, (double)weight);
    for (int i = 0; i < n; i++) {
        put(&o, i ? ",{\"x\":" : "{\"x\":");
        put_steps(&o, p[i] >> 16, d->steps);
        put(&o, ",\"y\":");
        put_steps(&o, p[i] & 0xffff, d->steps);
        put(&o, "}");
    }
    put(&o, "]}");
    uint32_t seq = say("doodle/stroke", &o, SENT_LINE);
    if (seq) g_line_seq = seq;
    return seq;
}

// ---------------------------------------------------------------- drawings, from what the server sends

// {"color":"#ffffff","weight":5,"layer":0,"points":[{"x":1,"y":2},...]}
static void read_line(int d, const char* line) {
    int eraser;
    uint32_t rgb = js_color(js_get(line, "color"), &eraser);
    JsList points = js_list(js_get(line, "points"));
    doodle_line(d, rgb, eraser, js_int(js_get(line, "layer"), 0), js_float(js_get(line, "weight")));
    for (const char* p; (p = js_next(&points, NULL));) {
        JsList xy = js_list(p);
        const char *key = NULL, *v;
        float at[2] = { 0, 0 };
        for (int i = 0; (v = js_next(&xy, &key)); i++) { // (or just the two numbers)
            int k = key ? key[1] - 'x' : i;
            if (k == 0 || k == 1) at[k] = js_float(v);
        }
        doodle_point(d, at[0], at[1]);
    }
    doodle_end(d);
}

// {"size":{"width":300,"height":300},"lines":[...]}. Returns its number (doodle.h), or -1.
static int read_doodle(const char* key, const char* val) {
    const char* size = js_get(val, "size");
    int d = doodle_make(key, js_int(js_get(size, "width"), 400), js_int(js_get(size, "height"), 400));
    JsList l = js_list(js_get(val, "lines"));
    if (d >= 0) doodle_at(d)->most = js_int(js_get(val, "maxPoints"), 0);
    for (const char* line; d >= 0 && (line = js_next(&l, NULL));) read_line(d, line);
    if (d >= 0) logf_pl(2, "player: drawing %s: %d lines, %u numbers", key, doodle_at(d)->lines, (unsigned)doodle_at(d)->len);
    else logf_pl(1, "player: no room for the drawing %s", key);
    return d;
}

// Asks the server for a drawing, a moment from now (one after another, if there are more).
static void look_again(const char* key, uint32_t in_ms) {
    if (g_look.at) return;
    if (strcmp(key, g_look.key)) {
        snprintf(g_look.key, sizeof(g_look.key), "%s", key);
        g_look.tries = 0;
    }
    if (g_look.tries++ < 5) g_look.at = now_ms() + in_ms;
}

// The drawing a value stands for: {"$ref":"<its key>"}, or -1 while it isn't here (it's asked for if it doesn't come).
static int drawing_of(const char* v) {
    char key[DOODLE_KEY];
    const char* name = js_get(v, "$ref");
    if (!name) name = js_get(v, "ref");
    if (!name) name = js_get(v, "key");
    js_str(name ? name : v, key, sizeof(key));
    int d = doodle_find(key);
    if (d < 0 && key[0]) look_again(key, LOOK_MS);
    return d;
}

// Copies what the game shows. A drawing written out in it is put away on its own, and only its name stays, as if the
// game had just named it.
static void copy_state(const char* v, char* out, size_t cap) {
    const char* end = js_end(v);
    size_t n = 0;
    int unnamed = 0;
    out[0] = 0;
    while (v && end && v < end) {
        const char* e = *v == '"' ? js_string_end(v) : v + 1;
        const char* val = e && !strncmp(v, "\"doodle\"", 8) ? js_ws(e) : NULL;
        char b[DOODLE_KEY + 40], key[DOODLE_KEY];
        const char* from = v;
        size_t k = e ? (size_t)(e - v) : cap;
        v = e;
        if (val && *val == ':' && !js_null(js_get(js_ws(val + 1), "lines"))) {
            val = js_ws(val + 1);
            js_str(js_get(val, "key"), key, sizeof(key));
            if (!key[0] || strchr(key, '"') || strchr(key, '\\')) snprintf(key, sizeof(key), "=%d", unnamed++);
            read_doodle(key, val);
            k = (size_t)snprintf(b, sizeof(b), "\"doodle\":{\"$ref\":\"%s\"}", key);
            from = b;
            v = js_end(val);
        }
        if (n + k >= cap) {
            logf_pl(1, "player: an object of %u bytes is too big to keep", (unsigned)(end - from));
            out[0] = 0;
            return;
        }
        memcpy(out + n, from, k);
        out[n += k] = 0;
    }
}

// ---------------------------------------------------------------- the pages, from what the game shows

static void note(const char* s, int bad) {
    snprintf(V.note, sizeof(V.note), "%s", s);
    V.bad = bad;
}

static void add_button(const char* label, int act) {
    if (V.buttons >= 3) return;
    snprintf(V.button[V.buttons], sizeof(V.button[0]), "%s", label);
    g_act[V.buttons++] = act;
}

// The player's own object, over the room's.
static const char* look(const char* name) {
    const char* v = js_get(g_mine, name);
    return v ? v : js_get(g_room_obj, name);
}

static void look_str(const char* name, char* out, size_t cap) {
    js_str(look(name), out, cap);
}

static void clear_answer(void) {
    memset(V.text, 0, sizeof(V.text));
    V.field = 0;
    V.sent = 0;
    V.shift = 1;
    V.symbols = 0;
    g_draft = 0;
    g_hand_in = 0;
    note("", 0);
}

static void open_quote(int on) {
    clear_answer();
    V.quoting = on;
    if (on) snprintf(V.text[0], sizeof(V.text[0]), "%s", g_quote);
    V.shift = !V.text[0][0];
}

static void wait_page(const char* message) {
    V.page = PLAYER_WAIT;
    V.buttons = 0;
    note("", 0);
    if (message[0]) snprintf(V.message, sizeof(V.message), "%s", message);
    else snprintf(V.message, sizeof(V.message), "%cLook at the TV!", PLAYER_LINE);
}

static void read_characters(const char* list) {
    JsList l = js_list(list);
    const char* a;
    V.avatars = 0;
    while (V.avatars < PLAYER_AVATARS && (a = js_next(&l, NULL))) {
        js_str(js_get(a, "name"), V.avatar_name[V.avatars], sizeof(V.avatar_name[0]));
        const char* is_free = js_get(a, "available");
        V.avatar_free[V.avatars] = !is_free || js_true(is_free);
        if (V.avatar_name[V.avatars][0]) V.avatars++;
    }
}

// The lobby, and the end (which offers another game): who starts, and what's being waited for.
static void read_lobby(int over) {
    char status[24], vip[40], line[160];
    int first, ready, counting;
    V.quote = 0;
    if (g_old) {
        first = js_true(look("playerIsVIP"));
        ready = js_true(look("gameCanStart"));
        counting = js_true(look("gameIsStarting"));
        over = js_true(look("gameFinished"));
        if (first && ready && !js_true(look("playerCanStartGame"))) first = 0;
        vip[0] = 0;
        read_characters(look("characters"));
    } else {
        look_str("status", status, sizeof(status));
        look_str("vipName", vip, sizeof(vip));
        look_str("responseKey", g_response_key, sizeof(g_response_key));
        look_str("textKey", g_text_key, sizeof(g_text_key));
        V.quote = !g_text_key[0] || over ? 0 : g_quote[0] ? 2 : 1;
        if (V.quoting && V.quote && !V.offline) { // (its page stays while others join)
            V.page = PLAYER_WRITE;
            V.fields = 1;
            V.max_len = 70;
            V.quip = V.idea = g_slogans = 0;
            snprintf(V.heading, sizeof(V.heading), "Victory quote");
            snprintf(V.hint, sizeof(V.hint), "Type your quote");
            snprintf(V.prompt, sizeof(V.prompt), "What will you say when you win?");
            return;
        }
        first = js_true(look("hasControls"));
        counting = !strcmp(status, "countdown");
        ready = over ? !counting : !strcmp(status, "canStart") ||
                (!status[0] && js_int(look("joinedPlayers"), 0) >= js_int(look("minPlayers"), 3));
        read_characters(look("avatars"));
    }
    if (over && V.page != PLAYER_END) g_turn++;
    V.page = over ? PLAYER_END : PLAYER_LOBBY;
    V.quoting = 0;
    snprintf(line, sizeof(line), "%s", counting ? "The game is starting!" : "");
    if (counting) {
        if (first) add_button("Cancel", ACT_CANCEL);
    } else if (ready && first) {
        if (over) {
            add_button("Same players", ACT_SAME);
            add_button("New players", ACT_NEW);
        } else {
            snprintf(line, sizeof(line), "Start once everyone has joined.");
            add_button("Everybody's in!", ACT_START);
        }
    } else if (!ready && !g_old) {
        int more = js_int(look("minPlayers"), 3) - js_int(look("joinedPlayers"), 0);
        if (more > 0) snprintf(line, sizeof(line), "%d more player%s needed to start.", more, more == 1 ? "" : "s");
    } else if (js_true(look("gamepadStart"))) {
        snprintf(line, sizeof(line), "The game is started with a controller: press A.");
    } else if (vip[0]) {
        snprintf(line, sizeof(line), over ? "Waiting for %s to choose." : "Waiting for %s to start the game.", vip);
    } else {
        snprintf(line, sizeof(line), "%s", ready ? "Waiting for the first player." : "Waiting for more players.");
    }
    note(line, 0);
}

static void read_writing(int fields) {
    char prompt[sizeof(V.prompt)], number[16], entry[40], error[sizeof(V.note)];
    int slogans = !g_old && !look("prompt"), next = 0; // (Tee K.O.: one after another, and an idea if the player asks for it)
    game_text(look(slogans ? "suggestion" : "prompt"), prompt, sizeof(prompt), 0);
    look_str("promptNumber", number, sizeof(number));
    look_str(slogans ? "writingId" : "entryId", entry, sizeof(entry));
    if (g_old && !js_null(look(fields > 1 ? "entries" : "entry"))) { // (handed in)
        char done[600];
        game_text(look("doneText"), done, sizeof(done), 1);
        if (!done[0]) snprintf(done, sizeof(done), "%cSent!\n%cWait for the other players.", PLAYER_HEADER, PLAYER_LINE);
        wait_page(done);
        return;
    }
    uint32_t id = mix(mix(mix(2166136261u, slogans ? "slogan" : prompt), number), entry);
    if (id != g_prompt_id || V.quoting) {
        next = slogans && V.page == PLAYER_WRITE && !V.quoting; // (the player is at it already)
        if (!next) g_turn++;
        if (!next || !g_next_slogan) clear_answer();
        else if (V.text[0][0]) g_draft = 1; // (typed before the game was ready for it: passed on now)
        g_prompt_id = id;
        g_next_slogan = 0;
    } else if (V.page != PLAYER_WRITE) { // (asked again)
        V.sent = 0;
        g_turn++;
    }
    V.page = PLAYER_WRITE;
    V.quoting = 0;
    g_slogans = slogans;
    V.idea = slogans && !prompt[0];
    if (!slogans) snprintf(V.prompt, sizeof(V.prompt), "%s", prompt);
    else if (prompt[0]) snprintf(V.prompt, sizeof(V.prompt), "Here's an idea: %.600s", prompt);
    else snprintf(V.prompt, sizeof(V.prompt), "Write a slogan for a T-shirt!");
    V.fields = fields < 1 ? 1 : fields > PLAYER_FIELDS ? PLAYER_FIELDS : fields;
    if (V.field >= V.fields) V.field = 0;
    V.max_len = js_int(look("maxLength"), 45);
    look_str("textKey", g_text_key, sizeof(g_text_key));
    look_str("responseKey", g_response_key, sizeof(g_response_key));
    int total = js_int(look("promptTotal"), 0);
    snprintf(V.hint, sizeof(V.hint), slogans ? "Type a slogan" : "Type your answer");
    if (slogans) snprintf(V.heading, sizeof(V.heading), "Slogans");
    else if (fields > 1) snprintf(V.heading, sizeof(V.heading), "Final prompt");
    else if (total > 0 && number[0]) snprintf(V.heading, sizeof(V.heading), "Prompt %s of %d", number, total);
    else look_str("instruction", V.heading, sizeof(V.heading));
    V.quip = !g_old && !slogans && fields <= 1;
    JsList l = js_list(g_old ? look("actions") : NULL); // (the older form lists its buttons)
    for (const char* a; (a = js_next(&l, NULL));) {
        char act[24];
        js_str(js_get(a, js_get(a, "action") ? "action" : "key"), act, sizeof(act));
        if (!strcmp(act, "safetyQuip")) V.quip = 1;
    }
    game_text(look("error"), error, sizeof(error), 0);
    if (error[0]) {
        note(error, 1);
        V.sent = 0;
    }
    if (g_old && js_true(look("autoSubmit")) && !V.sent) { // (time's up: what's there counts)
        char words[PLAYER_FIELDS * PLAYER_TEXT];
        answer(words, sizeof(words));
        say_words(words);
        V.sent = 1;
    }
}

static void read_vote(void) {
    char prompt[sizeof(V.prompt)], done[600], type[16];
    game_text(look("prompt"), prompt, sizeof(prompt), 0);
    if (g_old && !js_null(look("chosen"))) {
        char chosen[40] = "";
        game_text(look("chosen"), chosen, sizeof(chosen), 0);
        if (chosen[0] || *look("chosen") != '"') { // (voted)
            game_text(look("doneText"), done, sizeof(done), 1);
            if (!done[0]) snprintf(done, sizeof(done), "%cThanks for voting!", PLAYER_LINE);
            wait_page(done);
            return;
        }
    }
    uint32_t id = mix(2166136261u, prompt);
    static char choice[PLAYER_CHOICES][sizeof(V.choice[0])];
    int n = 0, shirts = 0;
    JsList l = js_list(look("choices"));
    for (const char* c; n < PLAYER_CHOICES && (c = js_next(&l, NULL));) {
        // (the answer: {"text"} or {"html"}; which it is: its number, or its key)
        const char* html = js_get(c, "html");
        game_text(js_null(html) ? js_get(c, "text") : c, choice[n], sizeof(choice[0]), 0);
        const char* key = js_get(c, g_old ? "key" : "choiceIndex");
        if (key) js_copy(key, g_choice_key[n], sizeof(g_choice_key[0]));
        else snprintf(g_choice_key[n], sizeof(g_choice_key[0]), "%d", n);
        js_str(js_get(c, "action"), g_choice_action[n], sizeof(g_choice_action[0]));
        if (js_true(js_get(c, "disabled"))) continue;
        id = mix(id, choice[n]);
        const char* doodle = js_get(c, "doodle");
        if (doodle) { // (a T-shirt, the words its slogan)
            shirts = 1;
            V.shirt[n].drawing = drawing_of(doodle);
            V.shirt[n].rgb = js_color(js_get(c, "background"), NULL);
            id = mix_value(id, doodle);
        }
        n++;
    }
    if (id != g_vote_id || V.page != PLAYER_VOTE) {
        if (id != g_vote_id || !V.sent) g_turn++;
        g_vote_id = id;
        V.sent = 0;
        V.chosen = -1;
    }
    V.page = PLAYER_VOTE;
    V.choices = n;
    V.shirts = shirts;
    memcpy(V.choice, choice, sizeof(V.choice));
    snprintf(V.prompt, sizeof(V.prompt), "%s", prompt);
    look_str("responseKey", g_response_key, sizeof(g_response_key));
    look_str("type", type, sizeof(type));
    g_vote_many = !strcmp(type, "multiple");
    if (V.chosen < 0) note("Tap your favorite.", 0);
}

// ---- drawing

static int say_paper(void) {
    char b[80];
    snprintf(b, sizeof(b), "{\"action\":\"background\",\"color\":\"#%06x\"}", (unsigned)player_papers[V.paper]);
    return say_object(g_response_key, b, SENT_OTHER) != 0;
}

static void read_drawing(void) {
    int d = drawing_of(look("doodle"));
    Doodle* on = doodle_at(d);
    if (!on) { // (what it's drawn on comes in a message of its own)
        wait_page("\1Get your pen ready...");
        return;
    }
    int fresh = V.page != PLAYER_DRAW || strcmp(g_canvas, on->key);
    if (fresh) {
        if (strcmp(g_canvas, on->key) || !on->locked) g_turn++;
        snprintf(g_canvas, sizeof(g_canvas), "%s", on->key);
        note("", 0);
        V.line_n = 0;
        V.sent = 0;
    }
    V.page = PLAYER_DRAW;
    V.canvas = d;
    if (on->locked) V.sent = 1;
    if (V.sent) V.line_n = 0;
    look_str("responseKey", g_response_key, sizeof(g_response_key));
    char idea[sizeof(V.prompt) - 8];
    game_text(look("suggestion"), idea, sizeof(idea), 0);
    snprintf(V.prompt, sizeof(V.prompt), idea[0] ? "Idea: %s" : "%s", idea);
    V.idea = !idea[0];
    if (fresh && !V.sent) say_paper(); // (the game takes the last colour it was told)
}

// The pen was lifted: the line is on the drawing here at once, and goes to the server.
static void end_line(void) {
    Doodle* d = doodle_at(V.canvas);
    int n = V.line_n;
    V.line_n = 0;
    if (!d || !n) return;
    n = doodle_thin(g_pen, n, PEN_OFF * d->steps);
    if (d->most > 0 && doodle_points(d) + n > d->most) { // (the server wouldn't take it)
        note("The drawing is full. Undo a line to add another.", 1);
        return;
    }
    uint32_t rgb = player_pens[V.pen];
    float weight = player_widths[V.width];
    if (!say_line(d, rgb, weight, g_pen, n)) {
        note("That line couldn't be sent. Try again.", 1);
        return;
    }
    if (++g_lines_sent == 5) logf_pl(2, "player: (more lines like these aren't logged)");
    doodle_line(V.canvas, rgb, 0, 0, weight);
    for (int i = 0; i < n; i++) doodle_point(V.canvas, (float)(g_pen[i] >> 16) / d->steps, (float)(g_pen[i] & 0xffff) / d->steps);
    doodle_end(V.canvas);
}

void player_pen(int down, float x, float y) {
    const Doodle* d = V.page == PLAYER_DRAW && !V.sent && !V.offline ? doodle_at(V.canvas) : NULL;
    if (!d) {
        V.line_n = 0;
        return;
    }
    if (!down) {
        end_line();
        return;
    }
    float half = player_widths[V.width] / 2;
    if (!V.line_n) {
        V.line = g_pen;
        V.line_id++;
        g_pen_x = x;
        g_pen_y = y;
        if (V.bad) note("", 0);
    } else {
        // The finger pulls the pen along on a short string, as it does on jackbox.tv: a trembling line comes out straight.
        float dx = x - g_pen_x, dy = y - g_pen_y, far = sqrtf(dx * dx + dy * dy);
        if (far < half + PEN_STEP) return;
        g_pen_x += dx * (far - half) / far;
        g_pen_y += dy * (far - half) / far;
    }
    // (all of the line stays on the drawing)
    g_pen_x = fmaxf(half, fminf((float)d->w - half, g_pen_x));
    g_pen_y = fmaxf(half, fminf((float)d->h - half, g_pen_y));
    uint32_t at = doodle_pack(d->steps, g_pen_x, g_pen_y);
    if (V.line_n && at == g_pen[V.line_n - 1]) return;
    g_pen[V.line_n++] = at;
    if (V.line_n < PEN_POINTS) return;
    end_line();
    V.line_id++;
    g_pen[0] = at;
    V.line_n = 1;
}

// ---- a drawing and a slogan on a T-shirt

static uint32_t say_shirt(int submit) {
    char b[100];
    snprintf(b, sizeof(b), "{%s\"drawingIndex\":%d,\"sloganIndex\":%d}", submit ? "\"action\":\"submit\"," : "", V.drawing_at, V.slogan_at);
    return say_object(g_response_key, b, submit ? SENT_SUBMIT : SENT_OTHER);
}

static void read_shirt(void) {
    const char *drawings = look("drawings"), *slogans = look("slogans");
    uint32_t id = mix_value(mix_value(2166136261u, drawings), slogans);
    if (id != g_shirt_id) V.drawing_at = V.slogan_at = 0;
    if (id != g_shirt_id || V.page != PLAYER_SHIRT) {
        g_shirt_id = id;
        V.sent = 0;
        note("", 0);
        g_turn++;
    }
    V.page = PLAYER_SHIRT;
    look_str("responseKey", g_response_key, sizeof(g_response_key));
    const char* d = js_item(drawings, V.drawing_at, &V.drawings);
    js_str(js_item(slogans, V.slogan_at, &V.slogans), V.choice[0], sizeof(V.choice[0]));
    V.shirts = 1;
    V.shirt[0].drawing = drawing_of(js_get(d, "doodle"));
    V.shirt[0].rgb = js_color(js_get(d, "background"), NULL);
}

// The drawings this page shows (and those it may show next) are kept.
static void keep_drawings(void) {
    int d[DOODLES], n = 0;
    if (V.page == PLAYER_DRAW) d[n++] = V.canvas;
    else if (V.page == PLAYER_VOTE && V.shirts) for (int i = 0; i < V.choices; i++) d[n++] = V.shirt[i].drawing;
    else if (V.page == PLAYER_SHIRT) {
        JsList l = js_list(look("drawings"));
        for (const char* c; n < DOODLES - 4 && (c = js_next(&l, NULL));) d[n++] = drawing_of(js_get(c, "doodle"));
    }
    doodle_show(d, n);
}

// What the game sent, for the log.
static void log_sent(const char* whose, const char* json) {
    size_t n = strlen(json);
    for (size_t at = 0; at < n && at < 1400; at += 350) logf_pl(2, "player: %s%s: %.350s", whose, at ? " (more)" : "", json + at);
}

static void read_state(void) {
    char kind[40];
    PlayerPage was = V.page;
    int known = 1;
    js_str(js_get(g_mine, "kind"), kind, sizeof(kind));
    g_old = !kind[0];
    if (g_old) look_str("state", kind, sizeof(kind));
    V.offline = 0;
    V.buttons = 0;
    V.shirts = 0;
    if (!strcmp(kind, "lobby") || !strcmp(kind, "Lobby")) read_lobby(0);
    else if (!strcmp(kind, "postGame")) read_lobby(1);
    else if (!strcmp(kind, "drawing")) read_drawing();
    else if (!strcmp(kind, "assembling")) read_shirt();
    else if (!strcmp(kind, "writing")) read_writing(js_true(look("isThriplash")) ? 3 : 1);
    else if (!strcmp(kind, "EnterSingleText")) read_writing(1);
    else if (!strcmp(kind, "EnterTextList")) read_writing(js_int(look("fieldCount"), 3));
    else if (!strcmp(kind, "voting") || !strcmp(kind, "MakeSingleChoice")) read_vote();
    else {
        static char message[sizeof(V.message)];
        game_text(look("message"), message, sizeof(message), 1);
        wait_page(message);
        known = !strcmp(kind, "waiting") || !strcmp(kind, "Logo");
    }
    if (V.page != PLAYER_LOBBY && V.page != PLAYER_WRITE) V.quoting = 0;
    if (V.page != PLAYER_DRAW) V.line_n = 0;
    keep_drawings();
    if (V.page == was) return;
    logf_pl(2, "player: the game shows \"%s\"", kind);
    if (g_old || !known) { // (the older form is only known from jackbox.tv's own page)
        log_sent("to the player", g_mine);
        log_sent("to the room", g_room_obj);
    }
}

// ---------------------------------------------------------------- connecting

static void hang_up(void) {
    if (P.sock) plat_sock_close(P.sock);
    P.sock = 0;
    P.conn++;
}

static void gone_buttons(void) {
    V.buttons = 0;
    if (g_room_now[0]) add_button(strcmp(g_room_now, P.room) ? "Join the new room" : "Join again", ACT_JOIN);
    add_button("Close", ACT_CLOSE);
}

// Out of the room, and why.
static void gone(const char* why) {
    logf_pl(2, "player: out of the room: %s", why);
    hang_up();
    P.step = STEP_OFF;
    V.page = PLAYER_GONE;
    V.offline = V.shirts = V.quoting = V.line_n = 0;
    note("", 0);
    snprintf(V.message, sizeof(V.message), "%c%s", PLAYER_LINE, why);
    gone_buttons();
    g_turn++;
}

// The server's own words for why not, in the user's.
static void refused(const char* error) {
    char low[120], line[200];
    size_t i = 0;
    for (; error[i] && i + 1 < sizeof(low); i++) low[i] = (char)tolower((unsigned char)error[i]);
    low[i] = 0;
    logf_pl(1, "player: the server said \"%s\"", low);
    if (strstr(low, "locked")) gone("This game has already started. You can join the next one.");
    else if (strstr(low, "full")) gone("The room is full.");
    else if (strstr(low, "no such") || strstr(low, "not found") || strstr(low, "ended")) gone("This room isn't open any more.");
    else if (strstr(low, "password")) gone("This room needs a password, and the GamePad can't type one in yet.");
    else {
        snprintf(line, sizeof(line), "Jackbox's server didn't let the GamePad in (%s).", low[0] ? low : "no reason given");
        gone(line);
    }
}

static char g_http[8192]; // the answer to a request (and the first messages after it)
static size_t g_http_n;

// The messages: a frame's head, then what's in it as it comes (one may come in many pieces, or several at once).
static struct {
    uint8_t head[14];
    size_t head_n;
    int fin, op;       // of the frame being read
    uint64_t left;     // of it still to come
    int in_frame, masked;
    uint8_t mask[4];
    uint32_t at;
    uint8_t ctl[126];  // a ping's or a close's few bytes
    size_t ctl_n;
    int skip;          // the message is too big, or not text
} F;
// (a drawing's message can be long: then it gets memory of its own)
static char g_msg_own[65536], *g_msg = g_msg_own;
static size_t g_msg_n, g_msg_cap = sizeof(g_msg_own);
#define MSG_MOST (4u << 20)

static void free_message(void) {
    if (g_msg != g_msg_own) free(g_msg);
    g_msg = g_msg_own;
    g_msg_cap = sizeof(g_msg_own);
    g_msg_n = 0;
}

// Room for this many bytes more (and a 0). 0: there is none.
static int message_room(uint64_t more) {
    if (g_msg_n + more < g_msg_cap) return 1;
    if (more > MSG_MOST || g_msg_n + more >= MSG_MOST) return 0;
    size_t cap = (g_msg_n + (size_t)more + 32768) & ~(size_t)16383;
    char* m = (char*)malloc(cap);
    if (!m) return 0;
    memcpy(m, g_msg, g_msg_n);
    if (g_msg != g_msg_own) free(g_msg);
    g_msg = m;
    g_msg_cap = cap;
    return 1;
}

static void begin(int step) {
    hang_up();
    memset(&F, 0, sizeof(F));
    free_message();
    g_http_n = 0;
    P.step = step;
    P.asked = 0;
    P.since = now_ms();
    P.sock = plat_sock_open(step == STEP_LOOKUP ? PLAYER_HOST : P.host, PLAYER_PORT, PLAYER_TLS);
}

// The connection broke (or was never made): tried again for a while if the player was in the room.
static void lost(const char* what) {
    uint64_t now = now_ms();
    hang_up();
    g_asked_n = 0;
    if (!P.id || strcmp(P.member_of, P.room)) {
        logf_pl(1, "player: %s", what);
        gone("Couldn't reach Jackbox's server.");
        return;
    }
    if (P.step == STEP_IN || !P.lost_at) {
        P.lost_at = now;
        P.tries = 0;
    }
    if (now - P.lost_at > RETRY_FOR_MS) {
        gone("The connection to Jackbox's server was lost.");
        return;
    }
    uint32_t wait = P.tries > 4 ? 10000u : 500u << P.tries;
    P.tries++;
    logf_pl(1, "player: %s: trying again in %u ms", what, (unsigned)wait);
    P.step = STEP_RETRY;
    P.retry_at = now + wait;
    V.offline = 1;
    V.line_n = 0;
    if (V.page == PLAYER_WRITE || V.page == PLAYER_VOTE || V.page == PLAYER_DRAW || V.page == PLAYER_SHIRT) { // (not known to have arrived)
        V.sent = 0;
        V.chosen = -1;
        g_hand_in = 0;
    }
}

static void base64(const uint8_t* in, size_t n, char* out) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        *out++ = T[v >> 18];
        *out++ = T[v >> 12 & 63];
        *out++ = i + 1 < n ? T[v >> 6 & 63] : '=';
        *out++ = i + 2 < n ? T[v & 63] : '=';
    }
    *out = 0;
}

static void ask(void) {
    OUT(o, 2600);
    if (P.step == STEP_LOOKUP) {
        put(&o, "GET /api/v2/rooms/");
        put_url(&o, P.room);
        putf(&o, " HTTP/1.1\r\nHost: %s\r\nAccept: application/json\r\nUser-Agent: Flashplayer Emu\r\nConnection: close\r\n\r\n", PLAYER_HOST);
    } else {
        uint8_t r[16];
        char key[32];
        plat_random(r, sizeof(r));
        base64(r, sizeof(r), key);
        put(&o, "GET /api/v2/rooms/");
        put_url(&o, P.room);
        put(&o, "/play?role=player&format=json&name=");
        put_url(&o, P.name);
        putf(&o, "&user-id=%s", P.user);
        if (P.id && !strcmp(P.member_of, P.room)) putf(&o, "&id=%d&secret=%s", P.id, P.secret);
        putf(&o, " HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n", P.host);
        putf(&o, "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Protocol: ecast-v0\r\nUser-Agent: Flashplayer Emu\r\n\r\n", key);
    }
    plat_sock_send(P.sock, (const uint8_t*)o.s, (uint32_t)o.n);
}

static const char* header(const char* name) {
    size_t n = strlen(name);
    for (const char* p = strstr(g_http, "\r\n"); p && p[2] && p[2] != '\r'; p = strstr(p + 2, "\r\n")) {
        size_t i = 0;
        while (i < n && tolower((unsigned char)p[2 + i]) == name[i]) i++;
        if (i == n && p[2 + n] == ':') {
            p += 3 + n;
            while (*p == ' ') p++;
            return p;
        }
    }
    return NULL;
}

// The answer's JSON, once all of it is there (or no more will come: then "" if there is none); NULL before that.
static const char* http_body(int closed) {
    static char whole[sizeof(g_http)];
    char* head_end = strstr(g_http, "\r\n\r\n");
    if (!head_end) return closed ? "" : NULL;
    const char* body = head_end + 4;
    const char* chunked = header("transfer-encoding");
    const char* len = header("content-length");
    int done = closed || g_http_n + 1 >= sizeof(g_http) || (len && strlen(body) >= strtoul(len, NULL, 10));
    if (chunked && !strncmp(chunked, "chunked", 7)) { // (each piece has its length, in hex, on a line before it)
        size_t n = 0;
        while (*body) {
            char* line_end;
            size_t k = strtoul(body, &line_end, 16);
            const char* data = strstr(line_end, "\r\n");
            if (!data || line_end == body) break;
            if (!k) done = 1;
            data += 2;
            if (!k || strlen(data) < k + 2) break;
            memcpy(whole + n, data, k); // (never more than came)
            n += k;
            body = data + k + 2;
        }
        whole[n] = 0;
        body = whole;
    }
    const char* start = strchr(body, '{');
    if (start && js_end(start)) return start;
    return done ? "" : NULL;
}

static void looked_up(const char* body) {
    char error[120];
    const char* b = js_get(body, "body");
    js_str(js_get(body, "error"), error, sizeof(error));
    if (!js_true(js_get(body, "ok")) || !b) {
        refused(error);
        return;
    }
    js_str(js_get(b, "host"), P.host, sizeof(P.host));
    if (!P.host[0]) snprintf(P.host, sizeof(P.host), "%s", PLAYER_HOST);
    char tag[40];
    js_str(js_get(b, "appTag"), tag, sizeof(tag));
    logf_pl(2, "player: the room is on %s (%s)", P.host, tag);
    int back = P.id && !strcmp(P.member_of, P.room); // (the player's own place is kept)
    if (!back && js_true(js_get(b, "locked"))) refused("room is locked");
    else if (!back && js_true(js_get(b, "full"))) refused("room is full");
    else if (!back && js_true(js_get(b, "passwordRequired"))) refused("password required");
    else begin(STEP_UPGRADE);
}

// ---------------------------------------------------------------- what the server says

static void take_object(const char* type, const char* o) {
    char key[DOODLE_KEY], mine[40], theirs[60], info[40];
    js_str(js_get(o, "key"), key, sizeof(key));
    if (!strcmp(type, "doodle")) {
        const Doodle* old = doodle_at(doodle_find(key));
        int locked = old && old->locked;
        if (!js_get(o, "val")) return;
        Doodle* d = doodle_at(read_doodle(key, js_get(o, "val")));
        if (d) d->locked = locked && d->lines; // (an empty one is a new one)
        if (!strcmp(key, g_look.key)) g_look.at = 0;
        return;
    }
    if (strcmp(type, "object") && strcmp(type, "text")) return;
    snprintf(mine, sizeof(mine), "player:%d", P.id);
    snprintf(info, sizeof(info), "info:%d", P.id);
    snprintf(theirs, sizeof(theirs), "bc:customer:%s", P.user);
    const char* val = js_get(o, "val");
    if (!val) return;
    if (!strcmp(key, info)) {
        char name[sizeof(V.name)];
        js_str(js_get(val, "name"), name, sizeof(name));
        if (name[0]) snprintf(V.name, sizeof(V.name), "%s", name);
        js_str(js_get(val, "avatar"), V.avatar, sizeof(V.avatar));
        return;
    }
    char* to = !strcmp(key, mine) || !strcmp(key, "player") || !strcmp(key, theirs) ? g_mine
             : !strcmp(key, "room") || !strcmp(key, "bc:room") ? g_room_obj : NULL;
    if (!to) return;
    size_t cap = to == g_mine ? sizeof(g_mine) : sizeof(g_room_obj);
    if (*val == '"') js_str(val, to, cap); // (JSON in a text)
    else copy_state(val, to, cap);
    if (!js_get(g_mine, "kind")) { // the older form keeps these in the player's object
        const char* me = js_get(g_mine, "playerInfo");
        char s[40];
        if (js_str(js_get(me, "username"), s, sizeof(s))) snprintf(V.name, sizeof(V.name), "%s", s);
        if (js_str(js_get(me, "avatar"), s, sizeof(V.avatar))) snprintf(V.avatar, sizeof(V.avatar), "%s", s);
    }
}

static void welcomed(const char* r) {
    const char *key = NULL, *e;
    char s[sizeof(P.secret)];
    int back = P.id && !strcmp(P.member_of, P.room);
    P.id = js_int(js_get(r, "id"), 0);
    js_str(js_get(r, "secret"), s, sizeof(s));
    if (s[0] || !back) snprintf(P.secret, sizeof(P.secret), "%s", s);
    snprintf(P.member_of, sizeof(P.member_of), "%s", P.room);
    js_str(js_get(r, "name"), s, sizeof(V.name));
    snprintf(V.name, sizeof(V.name), "%s", s[0] ? s : P.name);
    P.step = STEP_IN;
    P.lost_at = 0;
    P.tries = 0;
    g_asked_n = 0;
    g_line_seq = 0;
    memset(&g_look, 0, sizeof(g_look));
    doodle_forget_all(); // (they come again)
    g_mine[0] = g_room_obj[0] = 0;
    logf_pl(2, "player: in the room as player %d%s", P.id, back ? " again" : "");
    JsList l = js_list(js_get(r, "entities")); // {"player:2": ["object", {"key":...,"val":...}, {"locked":...}], ...}
    while ((e = js_next(&l, &key))) {
        char type[24], name[DOODLE_KEY];
        JsList parts = js_list(e);
        const char* t = js_next(&parts, NULL);
        js_str(t, type, sizeof(type));
        const char* o = t ? js_next(&parts, NULL) : NULL;
        if (!o) continue;
        take_object(type, o);
        js_str(js_get(o, "key"), name, sizeof(name));
        Doodle* d = strcmp(type, "doodle") ? NULL : doodle_at(doodle_find(name));
        if (d) d->locked = js_true(js_get(js_next(&parts, NULL), "locked"));
    }
    if (!back) V.page = PLAYER_WAIT; // (so that the first page counts as new)
    read_state();
    if (!g_mine[0] && V.page == PLAYER_WAIT) snprintf(V.message, sizeof(V.message), "%cYou're in!", PLAYER_LINE);
}

static void replied(uint32_t re, const char* opcode, const char* result) {
    int what = -1;
    for (int i = 0; i < g_asked_n; i++)
        if (g_asked[i].seq == re) {
            what = g_asked[i].what;
            memmove(g_asked + i, g_asked + i + 1, sizeof(g_asked[0]) * (size_t)(--g_asked_n - i));
            break;
        }
    int code = !strcmp(opcode, "error") ? js_int(js_get(result, "code"), 1) : 0;
    if (code) {
        char msg[120];
        js_str(js_get(result, "msg"), msg, sizeof(msg));
        logf_pl(1, "player: the server refused %s: %s (%d)", what == SENT_TEXT ? "the words" : what == SENT_SUBMIT ? "the answer"
                : what == SENT_VOTE ? "the vote" : what == SENT_LINE ? "a line" : what == SENT_LOCK ? "the drawing" : "a request", msg, code);
    }
    if (what == SENT_TEXT) {
        int handing_in = g_hand_in && re == g_hand_in;
        if (handing_in) g_hand_in = 0;
        if (code == 2021) { // (a word it doesn't allow)
            note("The game won't take those words. Try something else.", 1);
            V.sent = 0;
        } else if (handing_in && code) {
            note("That didn't arrive. Try again.", 1);
            V.sent = 0;
        } else if (handing_in && V.quoting) {
            snprintf(g_quote, sizeof(g_quote), "%s", V.text[0]);
            open_quote(0);
            read_state();
        } else if (handing_in && !g_old) {
            if (!say_action("submit", SENT_SUBMIT)) V.sent = 0;
        }
    } else if (what == SENT_SUBMIT && (V.page == PLAYER_WRITE || V.page == PLAYER_SHIRT)) {
        if (code) {
            V.sent = 0;
            note("That didn't arrive. Try again.", 1);
        } else if (V.page == PLAYER_WRITE && g_slogans && V.sent) { // (on to the next one)
            clear_answer();
            note("Sent! Write another one.", 0);
            g_next_slogan = 1;
        }
    } else if (code && what == SENT_VOTE && V.page == PLAYER_VOTE) {
        V.sent = 0;
        V.chosen = -1;
        note("That didn't arrive. Try again.", 1);
    } else if (what == SENT_LOCK && V.page == PLAYER_DRAW) {
        Doodle* d = doodle_at(V.canvas);
        if (code) {
            V.sent = 0;
            note("That didn't arrive. Try again.", 1);
        } else if (d) {
            d->locked = 1;
        }
    } else if (code && what == SENT_LINE) { // (then the server's drawing is another than the one here)
        if (V.page == PLAYER_DRAW && !V.sent) note("That didn't arrive. Try again.", 1);
        look_again(g_canvas, 300);
    } else if (what == SENT_LOOK && !strcmp(opcode, "doodle")) {
        g_look.tries = 0;
        if (g_line_seq > re) look_again(g_look.key, 300); // (lines were added since)
        else take_object(opcode, result);
        read_state();
    } else if (code == 2005 && what == SENT_LOOK && doodle_find(g_look.key) < 0) { // (there's no such drawing: an empty one)
        doodle_make(g_look.key, 300, 300);
        read_state();
    }
}

static void take_message(const char* m) {
    char op[40], type[24];
    js_str(js_get(m, "opcode"), op, sizeof(op));
    const char* result = js_get(m, "result");
    const char* re = js_get(m, "re");
    if (strcmp(op, "ok") && strcmp(op, "client/welcome")) logf_pl(2, "player: in %.300s", m); // (not the welcome's secret)
    if (P.step == STEP_WELCOME) {
        if (!strcmp(op, "client/welcome")) welcomed(result);
        else if (!strcmp(op, "error")) {
            char msg[120];
            js_str(js_get(result, "msg"), msg, sizeof(msg));
            refused(msg);
        }
        return;
    }
    if (re && js_int(re, 0) > 0) {
        replied((uint32_t)js_int(re, 0), op, result);
    } else if (!strncmp(op, "doodle", 6) || !strcmp(op, "lock")) {
        char key[DOODLE_KEY];
        js_str(js_get(result, "key"), key, sizeof(key));
        int d = doodle_find(key), own = js_int(js_get(result, "from"), 0) == P.id; // (own lines are on it already)
        if (!strcmp(op, "doodle")) {
            take_object(op, result);
            const Doodle* new = doodle_at(doodle_find(key));
            if (V.sent && new && !new->locked && !strcmp(key, g_canvas)) g_canvas[0] = 0; // (the next one, under the same name)
        } else if (d < 0 || own) return;
        else if (!strcmp(op, "doodle/line")) read_line(d, js_get(result, "val"));
        else if (!strcmp(op, "doodle/line/removed")) doodle_cut(d, js_int(js_get(result, "index"), -1));
        else if (!strcmp(op, "lock")) doodle_at(d)->locked = 1;
        read_state();
    } else if (!strcmp(op, "object") || !strcmp(op, "text")) {
        snprintf(type, sizeof(type), "%s", op);
        char key[80], mine[40];
        js_str(js_get(result, "key"), key, sizeof(key));
        snprintf(mine, sizeof(mine), "player:%d", P.id);
        take_object(type, result);
        if (!strcmp(key, mine) || !strncmp(key, "bc:", 3) || !strcmp(key, "room") || !strcmp(key, "player")) read_state();
    } else if (!strcmp(op, "room/exit")) {
        P.id = 0;
        gone("The game has closed the room.");
    } else if (!strcmp(op, "client/kicked") && js_int(js_get(result, "id"), P.id) == P.id) {
        P.id = 0;
        gone("You've been taken out of the room.");
    }
}

// A whole frame's worth of a message, or a control frame, has come.
static void frame_done(void) {
    F.in_frame = 0;
    F.head_n = 0;
    if (F.op == 9) {
        send_frame(10, (const char*)F.ctl, F.ctl_n);
    } else if (F.op == 8) {
        int code = F.ctl_n >= 2 ? F.ctl[0] << 8 | F.ctl[1] : 1005;
        logf_pl(2, "player: the server closed the connection (%d)", code);
        send_frame(8, (const char*)F.ctl, F.ctl_n >= 2 ? 2 : 0);
        if (code == 1000 || code == 1005) {
            P.id = 0;
            gone("The game has closed the room.");
        } else {
            lost("the connection was closed");
        }
    } else if (F.op < 8 && F.fin) {
        uint32_t conn = P.conn;
        if (F.skip) logf_pl(1, "player: a message was too big (or not text)");
        else {
            g_msg[g_msg_n] = 0;
            take_message(g_msg);
        }
        if (P.conn != conn) return; // (it ended the connection)
        free_message();
        F.skip = 0;
    }
}

static void take_frames(const uint8_t* p, size_t n) {
    uint32_t conn = P.conn;
    while (n && P.conn == conn && P.step >= STEP_WELCOME && P.step != STEP_RETRY) {
        if (!F.in_frame) {
            F.head[F.head_n++] = *p++;
            n--;
            if (F.head_n < 2) continue;
            size_t len = F.head[1] & 127, ext = len == 126 ? 2 : len == 127 ? 8 : 0;
            F.masked = F.head[1] >> 7;
            if (F.head_n < 2 + ext + (F.masked ? 4 : 0)) continue;
            uint64_t left = ext ? 0 : len;
            for (size_t i = 0; i < ext; i++) left = left << 8 | F.head[2 + i];
            if (F.masked) memcpy(F.mask, F.head + 2 + ext, 4);
            F.fin = F.head[0] >> 7;
            F.op = F.head[0] & 15;
            F.left = left;
            F.at = 0;
            F.in_frame = 1;
            F.ctl_n = 0;
            if (F.op == 2 || (F.op < 8 && !F.skip && !message_room(left))) F.skip = 1;
            if (!left) frame_done();
            continue;
        }
        size_t k = F.left < n ? (size_t)F.left : n;
        for (size_t i = 0; i < k; i++) {
            uint8_t b = F.masked ? p[i] ^ F.mask[F.at & 3] : p[i];
            F.at++;
            if (F.op >= 8) {
                if (F.ctl_n + 1 < sizeof(F.ctl)) F.ctl[F.ctl_n++] = b;
            } else if (!F.skip) {
                g_msg[g_msg_n++] = (char)b;
            }
        }
        p += k;
        n -= k;
        F.left -= k;
        if (!F.left) frame_done();
    }
}

static void take_http(const uint8_t* p, size_t n) {
    size_t k = sizeof(g_http) - 1 - g_http_n;
    if (k > n) k = n;
    memcpy(g_http + g_http_n, p, k);
    g_http_n += k;
    g_http[g_http_n] = 0;
    if (P.step == STEP_LOOKUP) {
        const char* body = http_body(0);
        if (body) looked_up(body);
        return;
    }
    char* end = strstr(g_http, "\r\n\r\n");
    if (!end) return;
    if (!strncmp(g_http, "HTTP/1.1 101", 12)) {
        // (what came after the answer's end is the first messages)
        static uint8_t rest[sizeof(g_http)];
        size_t at = (size_t)(end + 4 - g_http), more = g_http_n - at;
        memcpy(rest, g_http + at, more);
        P.step = STEP_WELCOME;
        P.since = now_ms();
        if (more) take_frames(rest, more);
        if (k < n) take_frames(p + k, n - k);
        return;
    }
    const char* body = http_body(0);
    if (!body) return;
    char error[120];
    if (!js_str(js_get(body, "error"), error, sizeof(error))) snprintf(error, sizeof(error), "%.40s", g_http);
    refused(error);
}

void player_frame(void) {
    if (P.step == STEP_OFF) return;
    uint64_t now = now_ms();
    if (P.step == STEP_RETRY) {
        if (now >= P.retry_at) begin(STEP_UPGRADE);
        return;
    }
    uint32_t sock = P.sock, conn = P.conn;
    int state = sock ? plat_sock_state(sock) : 2;
    if (state == 1 && !P.asked) {
        P.asked = 1;
        ask();
        P.heard = P.pinged = now;
    }
    if (state) {
        static uint8_t chunk[16384];
        uint32_t n;
        while (P.conn == conn && P.step != STEP_OFF && P.step != STEP_RETRY && (n = plat_sock_recv(sock, chunk, sizeof(chunk)))) {
            P.heard = now;
            if (P.step == STEP_LOOKUP || P.step == STEP_UPGRADE) take_http(chunk, n);
            else take_frames(chunk, n);
        }
        if (P.conn != conn || P.step == STEP_OFF || P.step == STEP_RETRY) return; // (it moved on)
    }
    if (state >= 2) {
        if (P.step == STEP_LOOKUP && g_http_n) looked_up(http_body(1));
        else lost(state == 2 ? "couldn't connect" : "the connection was lost");
        return;
    }
    if (P.step != STEP_IN) {
        if (now - P.since > CONNECT_MS) lost("no answer");
        return;
    }
    if (now - P.heard > QUIET_MS && now - P.pinged > QUIET_MS) {
        P.pinged = now;
        send_frame(9, "", 0);
    }
    if (g_draft && !g_old && !V.sent && !V.quoting && V.page == PLAYER_WRITE && now - g_draft_at >= DRAFT_MS) {
        char words[PLAYER_FIELDS * PLAYER_TEXT];
        answer(words, sizeof(words));
        say_words(words);
    }
    if (g_look.at && now >= g_look.at) {
        g_look.at = 0;
        if (say_key("doodle/get", g_look.key, SENT_LOOK)) logf_pl(1, "player: asked for the drawing %s", g_look.key);
    }
}

// ---------------------------------------------------------------- what the player does

// letters on two pages (shift makes capitals of the first)
static const char* const KEYS[2] = { "qwertyuiopasdfghjkl'zxcvbnm,.?!", "1234567890-/:;()$&@\"#%*+=_',.?!" };

PlayerKey player_key(const PlayerView* v, int i) {
    PlayerKey k = { 0, 0, 0, 0 };
    if (i < 0 || i >= PLAYER_KEYS) return k;
    const char* set = KEYS[v->symbols ? 1 : 0];
    int letter = -1;
    if (i < 20) { // two rows of ten
        k.row = (uint8_t)(i / 10);
        k.x = (uint8_t)(i % 10 * 2);
        k.w = 2;
        letter = i;
    } else if (i < 27) { // seven between Shift and Backspace
        k.row = 2;
        k.x = (uint8_t)(3 + (i - 20) * 2);
        k.w = 2;
        letter = i;
    } else {
        // Shift, Backspace, the other page, comma, space, full stop, question and exclamation marks, OK
        static const uint8_t AT[][4] = {
            { 2, 0, 3, PLAYER_K_SHIFT }, { 2, 17, 3, PLAYER_K_BACK }, { 3, 0, 3, PLAYER_K_SYMBOLS }, { 3, 3, 2, ',' },
            { 3, 5, 5, ' ' }, { 3, 10, 2, '.' }, { 3, 12, 2, '?' }, { 3, 14, 2, '!' }, { 3, 16, 4, PLAYER_K_OK },
        };
        size_t n = (size_t)i - 27;
        if (n >= sizeof(AT) / sizeof(AT[0])) return k;
        k.row = AT[n][0];
        k.x = AT[n][1];
        k.w = AT[n][2];
        k.c = AT[n][3];
        if (k.c == PLAYER_K_SHIFT && v->symbols) k.c = 0;
    }
    if (letter >= 0) {
        char c = set[letter];
        k.c = (uint8_t)(v->shift && !v->symbols ? toupper((unsigned char)c) : c);
    }
    return k;
}

// The next answer line that's still empty (after this one), or -1.
static int empty_field(const PlayerView* v) {
    for (int i = 1; i < v->fields; i++) {
        int f = (v->field + i) % v->fields;
        if (!v->text[f][0]) return f;
    }
    return -1;
}

const char* player_ok_label(const PlayerView* v) {
    if (v->page == PLAYER_NAME) return "Join";
    return v->text[v->field][0] && empty_field(v) >= 0 ? "Next" : "Submit";
}

static void join(const char* s) {
    char name[sizeof(P.name)] = "";
    size_t n = 0;
    while (*s == ' ') s++;
    for (; *s; s++) { // (what jackbox.tv lets through, in capitals)
        unsigned char c = (unsigned char)*s;
        if (c == '\'') n = put_letter(name, n, sizeof(name), 0x2019);
        else if (c >= 0x80 || isalnum(c) || (c >= ' ' && c <= '/') || c == '?' || c == '_') {
            if (n + 1 < sizeof(name)) name[n++] = (char)toupper(c), name[n] = 0;
        }
    }
    while (n && name[n - 1] == ' ') name[--n] = 0;
    if (!name[0]) {
        note("Type your name first.", 1);
        return;
    }
    if (!g_room_now[0]) {
        note("The game has no room open right now.", 1);
        return;
    }
    if (strcmp(name, P.name) || strcmp(g_room_now, P.member_of)) P.id = 0; // (someone new)
    if (!P.id) P.seq = 0;
    snprintf(P.name, sizeof(P.name), "%s", name);
    snprintf(P.room, sizeof(P.room), "%s", g_room_now);
    if (!P.user[0]) {
        uint8_t r[16];
        plat_random(r, sizeof(r));
        r[6] = (uint8_t)((r[6] & 15) | 0x40);
        r[8] = (uint8_t)((r[8] & 63) | 0x80);
        n = 0;
        for (int i = 0; i < 16; i++)
            n += (size_t)snprintf(P.user + n, sizeof(P.user) - n, "%s%02x", i == 4 || i == 6 || i == 8 || i == 10 ? "-" : "", r[i]);
    }
    logf_pl(2, "player: joining the room as %s", P.name);
    V.page = PLAYER_BUSY;
    V.avatar[0] = 0;
    V.offline = 0;
    V.buttons = 0;
    add_button("Cancel", ACT_CLOSE);
    note("", 0);
    snprintf(V.message, sizeof(V.message), "%cJoining the game...", PLAYER_LINE);
    snprintf(V.name, sizeof(V.name), "%s", P.name);
    g_prompt_id = g_vote_id = g_shirt_id = 0;
    g_canvas[0] = 0;
    g_lines_sent = 0;
    V.quoting = 0;
    if (!P.id) g_quote[0] = 0;
    P.lost_at = 0;
    P.tries = 0;
    begin(STEP_LOOKUP);
}

static void hand_in(void) {
    char words[PLAYER_FIELDS * PLAYER_TEXT];
    answer(words, sizeof(words));
    if (!words[0]) {
        note(V.quoting ? "Type your quote first." : g_slogans ? "Type a slogan first." : "Type an answer first.", 1);
        return;
    }
    note("", 0);
    uint32_t seq = say_words(words);
    if (!seq) {
        note("That couldn't be sent. Try again.", 1);
        return;
    }
    g_hand_in = seq;
    V.sent = 1;
}

static void press_key(uint8_t c) {
    char* t = V.text[V.field];
    size_t n = strlen(t);
    if (c == PLAYER_K_OK) {
        int next = t[0] && V.page == PLAYER_WRITE ? empty_field(&V) : -1;
        if (V.page == PLAYER_NAME) join(V.text[0]);
        else if (next >= 0) {
            V.field = next;
            V.shift = 1;
            V.symbols = 0;
        } else {
            hand_in();
        }
        return;
    }
    if (c == PLAYER_K_SHIFT) {
        V.shift = !V.shift;
        return;
    }
    if (c == PLAYER_K_SYMBOLS) {
        V.symbols = !V.symbols;
        return;
    }
    if (c == PLAYER_K_BACK) {
        if (!n) return;
        do n--; while (n && ((unsigned char)t[n] & 0xc0) == 0x80);
        t[n] = 0;
    } else {
        if (c < 32 || letters(t) >= V.max_len || n + 2 > PLAYER_TEXT) return;
        t[n] = (char)c;
        t[n + 1] = 0;
        if (V.symbols && c == ' ') V.symbols = 0; // (back to letters after a number)
    }
    V.shift = V.page == PLAYER_NAME || !t[0];
    if (V.note[0]) note("", 0);
    g_draft = V.page == PLAYER_WRITE;
}

static void hand_in_drawing(void) {
    const Doodle* d = doodle_at(V.canvas);
    V.line_n = 0;
    if (!d || !d->lines) {
        note("Draw something first.", 1);
        return;
    }
    if (!say_key("lock", d->key, SENT_LOCK)) {
        note("That couldn't be sent. Try again.", 1);
        return;
    }
    V.sent = 1;
    note("Sent!", 0);
}

static void turn_shirt(int what) { // (0, 1: the drawing before, the next; 2, 3: the slogan)
    int* at = what < 2 ? &V.drawing_at : &V.slogan_at, n = what < 2 ? V.drawings : V.slogans;
    if (n < 2) return;
    *at = (*at + (what & 1 ? 1 : n - 1)) % n;
    say_shirt(0); // (what's chosen when time runs out counts)
    read_state();
}

void player_press(int id) {
    int writing = (V.page == PLAYER_WRITE && !V.sent && !V.offline) || V.page == PLAYER_NAME;
    if (id >= PLAYER_KEY && id < PLAYER_KEY + PLAYER_KEYS) {
        PlayerKey k = player_key(&V, id - PLAYER_KEY);
        if (writing && k.c) press_key(k.c);
    } else if (id >= PLAYER_FIELD && id < PLAYER_FIELD + PLAYER_FIELDS) {
        if (!writing || id - PLAYER_FIELD >= V.fields) return;
        V.field = id - PLAYER_FIELD;
        V.shift = V.page == PLAYER_NAME || !V.text[V.field][0];
    } else if (id == PLAYER_QUIP) {
        if (V.page != PLAYER_WRITE || !writing || !V.quip) return;
        // (the older form: a sign in place of the words)
        if (g_old ? say_words("\xe2\x81\x87") : say_action("safetyQuip", SENT_SUBMIT)) V.sent = 1;
    } else if (id == PLAYER_IDEA) {
        if (!V.idea || V.sent || V.offline || (V.page != PLAYER_WRITE && V.page != PLAYER_DRAW)) return;
        if (say_action("suggestion", SENT_OTHER)) V.idea = 0;
    } else if (id == PLAYER_QUOTE) {
        if (!V.quote || V.offline || (V.page != PLAYER_LOBBY && !V.quoting)) return;
        open_quote(!V.quoting);
        read_state();
    } else if (id >= PLAYER_PEN && id < PLAYER_PEN + PLAYER_PENS) {
        if (V.page != PLAYER_DRAW || V.sent) return;
        end_line(); // (what's drawn already keeps its colour)
        V.pen = id - PLAYER_PEN;
    } else if (id >= PLAYER_WIDTH && id < PLAYER_WIDTH + PLAYER_WIDTHS) {
        if (V.page != PLAYER_DRAW || V.sent) return;
        end_line();
        V.width = id - PLAYER_WIDTH;
    } else if (id >= PLAYER_PAPER && id < PLAYER_PAPER + PLAYER_PAPERS) {
        if (V.page != PLAYER_DRAW || V.sent || V.offline) return;
        V.paper = id - PLAYER_PAPER;
        say_paper();
    } else if (id == PLAYER_UNDO) {
        const Doodle* d = V.page == PLAYER_DRAW && !V.sent && !V.offline ? doodle_at(V.canvas) : NULL;
        uint32_t seq = d && d->lines ? say_key("doodle/undo", d->key, SENT_LINE) : 0;
        if (!seq) return;
        g_line_seq = seq;
        doodle_cut(V.canvas, -1);
        if (V.bad) note("", 0);
    } else if (id == PLAYER_SUBMIT) {
        if (V.sent || V.offline) return;
        if (V.page == PLAYER_DRAW) hand_in_drawing();
        else if (V.page == PLAYER_SHIRT && V.drawings && V.slogans && say_shirt(1)) {
            V.sent = 1;
            note("Sent!", 0);
        }
    } else if (id >= PLAYER_TURN && id < PLAYER_TURN + 4) {
        if (V.page == PLAYER_SHIRT && !V.sent && !V.offline) turn_shirt(id - PLAYER_TURN);
    } else if (id >= PLAYER_PICK && id < PLAYER_PICK + PLAYER_AVATARS) {
        int i = id - PLAYER_PICK;
        if (V.page != PLAYER_LOBBY || i >= V.avatars || !V.avatar_free[i]) return;
        char b[100];
        snprintf(b, sizeof(b), "{\"action\":\"avatar\",\"%s\":\"%s\"}", g_old ? "name" : "avatar", V.avatar_name[i]);
        if (g_old) say_game(b, SENT_OTHER);
        else say_object(g_response_key, b, SENT_OTHER);
    } else if (id >= PLAYER_CHOICE && id < PLAYER_CHOICE + PLAYER_CHOICES) {
        int i = id - PLAYER_CHOICE;
        if (V.page != PLAYER_VOTE || V.sent || V.offline || i >= V.choices) return;
        char b[160];
        if (!g_old) snprintf(b, sizeof(b), "{\"choiceIndex\":%s}", g_choice_key[i]);
        else if (g_vote_many) snprintf(b, sizeof(b), "{\"action\":\"submit\",\"choice\":\"%s\"}", g_choice_key[i]);
        else snprintf(b, sizeof(b), "{\"action\":\"%s\",\"choice\":%s}", g_choice_action[i][0] ? g_choice_action[i] : "choose", g_choice_key[i]);
        if (!(g_old ? say_game(b, SENT_VOTE) : say_object(g_response_key, b, SENT_VOTE))) return;
        V.sent = 1;
        V.chosen = i;
        note("Thanks for voting!", 0);
    } else if (id >= PLAYER_BUTTON && id < PLAYER_BUTTON + V.buttons) {
        switch (g_act[id - PLAYER_BUTTON]) {
        case ACT_START: say_action("start", SENT_OTHER); break;
        case ACT_CANCEL: say_action("cancel", SENT_OTHER); break;
        case ACT_SAME: say_action(g_old ? "PostGame_Continue" : "samePlayers", SENT_OTHER); break;
        case ACT_NEW: say_action(g_old ? "PostGame_NewGame" : "newPlayers", SENT_OTHER); break;
        case ACT_JOIN: join(P.name); break;
        case ACT_CLOSE: player_stop(); break;
        default: break;
        }
    }
}

int player_plays(const char* game) {
    return !strcmp(game, "quiplash3") || !strcmp(game, "awshirt"); // (Tee K.O.)
}

void player_open(const char* room, const char* name) {
    if (P.step != STEP_OFF) return;
    memset(&V, 0, sizeof(V));
    V.chosen = -1;
    V.canvas = -1;
    V.pen = PLAYER_PENS - 1; // (white: it shows on every colour there is to draw on)
    V.page = PLAYER_NAME;
    V.fields = 1;
    V.max_len = PLAYER_NAME_LEN;
    V.shift = 1;
    snprintf(V.heading, sizeof(V.heading), "Play on the GamePad");
    snprintf(V.prompt, sizeof(V.prompt), "What's your name?");
    snprintf(V.text[0], sizeof(V.text[0]), "%s", name ? name : "");
    for (size_t n = strlen(V.text[0]); letters(V.text[0]) > PLAYER_NAME_LEN;) V.text[0][--n] = 0;
    player_room(room);
}

void player_room(const char* room) {
    if (!strcmp(room, g_room_now)) return;
    snprintf(g_room_now, sizeof(g_room_now), "%s", room);
    if (V.page == PLAYER_GONE) gone_buttons();
}

void player_stop(void) {
    if (P.step == STEP_IN) {
        static const char BYE[2] = { 0x03, (char)0xe8 }; // (1000: done)
        send_frame(8, BYE, 2);
    }
    if (P.step != STEP_OFF) logf_pl(2, "player: left the room");
    hang_up();
    P.step = STEP_OFF;
    memset(&V, 0, sizeof(V));
    free_message();
    doodle_forget_all();
}

const PlayerView* player_view(void) {
    return &V;
}

uint32_t player_turn(void) {
    return g_turn;
}

const char* player_joined_as(void) {
    return P.step == STEP_IN ? P.name : "";
}
