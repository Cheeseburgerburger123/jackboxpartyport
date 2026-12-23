// Drawings, as Jackbox's games pass them to phones and back: lines of one colour and width each, through points in the
// drawing's own units. They share one block of memory; when it runs short, the one not looked at for longest goes.
//
// player.c fills them in (from the server, and from the player's pen), ui.c draws them.
#pragma once
#include <stdint.h>

#define DOODLE_KEY 80
#define DOODLES 24

typedef struct {
    char key[DOODLE_KEY]; // its name on the server ("": this place is free)
    int w, h;             // its size, in units
    float steps;          // its points are kept in steps, this many to a unit
    int lines;
    int most;             // it may have this many points in all (0: any number)
    uint32_t serial;      // another one after every change but a line added at the end
    uint32_t before;      // the last one, if the change was a line taken away (0: another), and where that was: from
    float cut[4];         // x, y to x, y, in units
    int locked;           // handed in: it takes no more lines
    int on_page;          // it shows, so it isn't thrown out
    uint32_t at, len;     // its words in the block
    uint32_t seen;
} Doodle;

typedef struct {
    uint32_t rgb;
    int eraser, layer;    // (an eraser takes away what's drawn on its layer and the ones below)
    float weight;         // how wide, in units
    int n;
    const uint32_t* p;    // its points: x << 16 | y, in steps
} DoodleLine;

void doodle_forget_all(void);
// The drawing with this name: its number, or -1.
int doodle_find(const char* key);
// An empty one with this name (in place of the one that has it). -1: there's no room for another.
int doodle_make(const char* key, int w, int h);
// (NULL for -1. Good until a drawing is added to, made or forgotten, as are its lines' points.)
Doodle* doodle_at(int d);
// These show now, and no others.
void doodle_show(const int* d, int n);

// Its lines, the oldest first: for (const uint32_t* p = doodle_lines(d); (p = doodle_next(d, p, &line));)
const uint32_t* doodle_lines(const Doodle* d);
const uint32_t* doodle_next(const Doodle* d, const uint32_t* p, DoodleLine* line);
// How many points they have together.
int doodle_points(const Doodle* d);

// Adds a line at the end, point after point (in units). doodle_end returns 0 if nothing of it was kept.
void doodle_line(int d, uint32_t rgb, int eraser, int layer, float weight);
void doodle_point(int d, float x, float y);
int doodle_end(int d);
// Takes a line away (-1: the last). Returns 0 if there is none.
int doodle_cut(int d, int line);

// A point in units as it's kept.
uint32_t doodle_pack(float steps, float x, float y);
// Leaves out the points a line looks the same without (none of them further than `off` steps from it), in place.
// Returns how many are left. At most DOODLE_THIN points at a time.
#define DOODLE_THIN 1024
int doodle_thin(uint32_t* p, int n, float off);
