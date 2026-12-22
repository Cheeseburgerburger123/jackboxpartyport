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
#include "player.h"
#include "../rw_core.h"
#include <ctype.h>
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
static char g_mine[24576], g_room_obj[24576]; // what the game shows this player, and everyone (JSON)
static uint32_t g_prompt_id, g_vote_id;       // which prompt and vote are on the page
static char g_text_key[40], g_response_key[40];
static char g_choice_action[PLAYER_CHOICES][24], g_choice_key[PLAYER_CHOICES][40]; // (JSON values)
static int g_vote_many;      // the older form's "multiple" vote
static int g_draft;          // words typed since they were last passed on
static uint64_t g_draft_at;
static uint32_t g_hand_in;   // the words were sent to be handed in: the submit follows once the server took them

enum { ACT_NONE, ACT_START, ACT_CANCEL, ACT_SAME, ACT_NEW, ACT_JOIN, ACT_CLOSE };
static int g_act[3];

enum { SENT_OTHER, SENT_TEXT, SENT_SUBMIT, SENT_VOTE };
static struct { uint32_t seq; int what; } g_asked[8]; // what was sent and not answered yet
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

static int js_int(const char* v, int none) {
    return v && (*v == '-' || isdigit((unsigned char)*v)) ? atoi(v) : none;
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

static int letters(const char* s) {
    int n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xc0) != 0x80;
    return n;
}

static uint32_t mix(uint32_t h, const char* s) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return (h ^ 255u) * 16777619u;
}

// ---------------------------------------------------------------- sending

typedef struct { char s[2600]; size_t n; } Out;

static void put(Out* o, const char* s) {
    size_t n = strlen(s);
    if (o->n + n >= sizeof(o->s)) return;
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
    static uint8_t f[sizeof(((Out*)0)->s) + 16];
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
    static Out o;
    o.n = 0;
    uint32_t seq = P.seq + 1;
    putf(&o, "{\"seq\":%u,\"opcode\":\"%s\",\"params\":", (unsigned)seq, opcode);
    put(&o, params->s);
    put(&o, "}");
    if (!send_frame(1, o.s, o.n)) {
        logf_pl(1, "player: couldn't send %s", opcode);
        return 0;
    }
    P.seq = seq;
    logf_pl(2, "player: out %.250s", o.s);
    if (g_asked_n == (int)(sizeof(g_asked) / sizeof(g_asked[0]))) memmove(g_asked, g_asked + 1, sizeof(g_asked[0]) * (size_t)--g_asked_n);
    g_asked[g_asked_n].seq = seq;
    g_asked[g_asked_n++].what = what;
    return seq;
}

// Changes one of the objects the game set out for this player.
static uint32_t say_object(const char* key, const char* val, int what) {
    static Out o;
    o.n = 0;
    put(&o, "{\"key\":");
    put_json(&o, key);
    put(&o, ",\"val\":");
    put(&o, val);
    put(&o, "}");
    return key[0] ? say("object/update", &o, what) : 0;
}

// A message to the game itself (the older form).
static uint32_t say_game(const char* body, int what) {
    static Out o;
    o.n = 0;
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
    static Out o;
    o.n = 0;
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
        first = js_true(look("hasControls"));
        counting = !strcmp(status, "countdown");
        ready = over ? !counting : !strcmp(status, "canStart") ||
                (!status[0] && js_int(look("joinedPlayers"), 0) >= js_int(look("minPlayers"), 3));
        read_characters(look("avatars"));
    }
    if (over && V.page != PLAYER_END) g_turn++;
    V.page = over ? PLAYER_END : PLAYER_LOBBY;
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
    game_text(look("prompt"), prompt, sizeof(prompt), 0);
    look_str("promptNumber", number, sizeof(number));
    look_str("entryId", entry, sizeof(entry));
    if (g_old && !js_null(look(fields > 1 ? "entries" : "entry"))) { // (handed in)
        char done[600];
        game_text(look("doneText"), done, sizeof(done), 1);
        if (!done[0]) snprintf(done, sizeof(done), "%cSent!\n%cWait for the other players.", PLAYER_HEADER, PLAYER_LINE);
        wait_page(done);
        return;
    }
    uint32_t id = mix(mix(mix(2166136261u, prompt), number), entry);
    if (id != g_prompt_id) {
        g_prompt_id = id;
        clear_answer();
        g_turn++;
    } else if (V.page != PLAYER_WRITE) { // (asked again)
        V.sent = 0;
        g_turn++;
    }
    V.page = PLAYER_WRITE;
    snprintf(V.prompt, sizeof(V.prompt), "%s", prompt);
    V.fields = fields < 1 ? 1 : fields > PLAYER_FIELDS ? PLAYER_FIELDS : fields;
    if (V.field >= V.fields) V.field = 0;
    V.max_len = js_int(look("maxLength"), 45);
    look_str("textKey", g_text_key, sizeof(g_text_key));
    look_str("responseKey", g_response_key, sizeof(g_response_key));
    int total = js_int(look("promptTotal"), 0);
    if (fields > 1) snprintf(V.heading, sizeof(V.heading), "Final prompt");
    else if (total > 0 && number[0]) snprintf(V.heading, sizeof(V.heading), "Prompt %s of %d", number, total);
    else look_str("instruction", V.heading, sizeof(V.heading));
    V.quip = !g_old && fields <= 1;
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
    int n = 0;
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
    memcpy(V.choice, choice, sizeof(V.choice));
    snprintf(V.prompt, sizeof(V.prompt), "%s", prompt);
    look_str("responseKey", g_response_key, sizeof(g_response_key));
    look_str("type", type, sizeof(type));
    g_vote_many = !strcmp(type, "multiple");
    if (V.chosen < 0) note("Tap your favorite.", 0);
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
    if (!strcmp(kind, "lobby") || !strcmp(kind, "Lobby")) read_lobby(0);
    else if (!strcmp(kind, "postGame")) {
        look_str("responseKey", g_response_key, sizeof(g_response_key));
        read_lobby(1);
    } else if (!strcmp(kind, "writing")) read_writing(js_true(look("isThriplash")) ? 3 : 1);
    else if (!strcmp(kind, "EnterSingleText")) read_writing(1);
    else if (!strcmp(kind, "EnterTextList")) read_writing(js_int(look("fieldCount"), 3));
    else if (!strcmp(kind, "voting") || !strcmp(kind, "MakeSingleChoice")) read_vote();
    else {
        static char message[sizeof(V.message)];
        game_text(look("message"), message, sizeof(message), 1);
        wait_page(message);
        known = !strcmp(kind, "waiting") || !strcmp(kind, "Logo");
    }
    if (V.page == PLAYER_LOBBY && !g_old) look_str("responseKey", g_response_key, sizeof(g_response_key));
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
    V.offline = 0;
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
static char g_msg[65536];
static size_t g_msg_n;

static void begin(int step) {
    hang_up();
    memset(&F, 0, sizeof(F));
    g_msg_n = 0;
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
    if (V.page == PLAYER_WRITE || V.page == PLAYER_VOTE) { // (not known to have arrived)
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
    static Out o;
    o.n = 0;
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
    char key[80], mine[40], theirs[60], info[40];
    if (strcmp(type, "object") && strcmp(type, "text")) return;
    js_str(js_get(o, "key"), key, sizeof(key));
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
    if (*val == '"') js_str(val, to, sizeof(g_mine)); // (JSON in a text)
    else js_copy(val, to, sizeof(g_mine));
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
    g_mine[0] = g_room_obj[0] = 0;
    logf_pl(2, "player: in the room as player %d%s", P.id, back ? " again" : "");
    JsList l = js_list(js_get(r, "entities")); // {"player:2": ["object", {"key":...,"val":...}, {...}], ...}
    while ((e = js_next(&l, &key))) {
        char type[24];
        JsList parts = js_list(e);
        const char* t = js_next(&parts, NULL);
        js_str(t, type, sizeof(type));
        const char* o = t ? js_next(&parts, NULL) : NULL;
        if (o) take_object(type, o);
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
                : what == SENT_VOTE ? "the vote" : "a request", msg, code);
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
        } else if (handing_in && !g_old) {
            if (!say_action("submit", SENT_SUBMIT)) V.sent = 0;
        }
    } else if (code && what == SENT_SUBMIT && V.page == PLAYER_WRITE) {
        V.sent = 0;
    } else if (code && what == SENT_VOTE && V.page == PLAYER_VOTE) {
        V.sent = 0;
        V.chosen = -1;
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
        if (F.skip) logf_pl(1, "player: a message was too big (or not text)");
        else {
            g_msg[g_msg_n] = 0;
            take_message(g_msg);
        }
        g_msg_n = 0;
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
            if (F.op == 2) F.skip = 1;
            if (!left) frame_done();
            continue;
        }
        size_t k = F.left < n ? (size_t)F.left : n;
        for (size_t i = 0; i < k; i++) {
            uint8_t b = F.masked ? p[i] ^ F.mask[F.at & 3] : p[i];
            F.at++;
            if (F.op >= 8) {
                if (F.ctl_n + 1 < sizeof(F.ctl)) F.ctl[F.ctl_n++] = b;
            } else if (g_msg_n + 1 < sizeof(g_msg)) {
                g_msg[g_msg_n++] = (char)b;
            } else {
                F.skip = 1;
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
        static uint8_t chunk[4096];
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
    if (g_draft && !g_old && !V.sent && V.page == PLAYER_WRITE && now - g_draft_at >= DRAFT_MS) {
        char words[PLAYER_FIELDS * PLAYER_TEXT];
        answer(words, sizeof(words));
        say_words(words);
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
    g_prompt_id = g_vote_id = 0;
    P.lost_at = 0;
    P.tries = 0;
    begin(STEP_LOOKUP);
}

static void hand_in(void) {
    char words[PLAYER_FIELDS * PLAYER_TEXT];
    answer(words, sizeof(words));
    if (!words[0]) {
        note("Type an answer first.", 1);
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
    if (V.bad) note("", 0);
    g_draft = V.page == PLAYER_WRITE;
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
    return !strcmp(game, "quiplash3");
}

void player_open(const char* room, const char* name) {
    if (P.step != STEP_OFF) return;
    memset(&V, 0, sizeof(V));
    V.chosen = -1;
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
